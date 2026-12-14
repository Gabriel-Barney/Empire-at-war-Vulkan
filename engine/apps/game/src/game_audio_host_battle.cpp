#include "alamo/game/game_audio_host.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"  // c_atof
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/hangar/contents.hpp"
#ifdef ALAMO_GAME_HAVE_AUDIO
#include "alamo/audio/audio_db.hpp"
#include "alamo/audio/audio_system.hpp"
#include "alamo/audio/game_audio.hpp"
#include "alamo/audio/game_audio_data.hpp"

namespace alamo::game {
namespace {
Vec3 v3(const tactical::Vec3& v) { return {v.x, v.y, v.z}; }
}  // namespace

void GameAudioHost::battle_tick(const sim::TacticalBattle& battle, const objects::ObjectStore& store, const objects::GameObjectTypes& types,
                                int32_t local_player, const std::function<bool(objects::ObjectId)>& script_hidden) {
    if (!game_) return;
    const sim::LiveBattleReadView rv(battle);
    retreating_player_ = rv.retreating_player();
    bool combat = false;
    auto handle_of = [&store](int64_t id) { return store.find(static_cast<objects::ObjectId>(id)); };
    auto owner_of = [&](int64_t id) {
        const objects::ObjectHandle h = handle_of(id);
        return store.exists(h) ? store.owner(h) : -1;
    };
    // Battle units new since the last tick: ambient loop + engine mode enter (object_spawned). STATION_HANGARS_SOUND §3:
    // every locomotor service reports moving (the sim's test: speed > 0 and >= 1.1 x SpaceIdleMovementSpeed) - ambient
    // moving chatter and the audio-side engine switch; outside hyperspace states. Audible = not Lua-hidden or fogged for
    // the local player (object_mute; running loops are muted, never stopped).
    if (!super_weapon_types_ready_) {  // legacy docs/re/AUDIO.md §2.3: the factions' Faction_Super_Weapon types
        super_weapon_types_ready_ = true;
        for (const audio::FactionAudio& f : game_data_->factions()) {
            const objects::TypeIndex t = types.resolve_name(f.get("Faction_Super_Weapon"));
            if (t != objects::kNone && std::find(super_weapon_types_.begin(), super_weapon_types_.end(), t) == super_weapon_types_.end())
                super_weapon_types_.push_back(t);
        }
    }
    bool super_weapon = false;
    std::vector<objects::ObjectId> live;
    for (const objects::ObjectId id : rv.movement_unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) continue;
        live.push_back(id);
        // [port] any owner: only the Empire names a Faction_Super_Weapon (Death_Star) in shipped data.
        if (std::find(super_weapon_types_.begin(), super_weapon_types_.end(), store.type(h)) != super_weapon_types_.end())
            super_weapon = true;
        if (const auto sp = std::lower_bound(spawned_.begin(), spawned_.end(), id); sp == spawned_.end() || *sp != id) {
            spawned_.insert(sp, id);
            game_->object_spawned(static_cast<uint64_t>(id), sounds(types, store.type(h)), store.position(h));
            ++stats_.spawned;
        }
        const ObjectMute mute = object_mute(rv.is_stealthed(id, rv.frame()),
                                            script_hidden && script_hidden(id),  // Lua Hide(true) mutes the object's sound
                                            rv.fog_object_hidden(local_player, id, false));
        if (mute.inaudible) inaudible_.insert(static_cast<uint64_t>(id));
        else inaudible_.erase(static_cast<uint64_t>(id));
        if (mute.hidden) hidden_.insert(static_cast<uint64_t>(id));
        else hidden_.erase(static_cast<uint64_t>(id));
        if (rv.hyperspace_departing(id)) continue;  // hyperspace states: the locomotor leaves the loops alone
        const bool moving = rv.engine_moving(rv.movement_speed(id));
        game_->object_moving(static_cast<uint64_t>(id), moving);
    }
    if (!super_weapon && rv.lead_object() != objects::kNoObjectId) {  // the spawned super weapon (§4.8 lead object)
        const objects::ObjectHandle lh = store.find(rv.lead_object());
        super_weapon = store.alive(lh) && std::find(super_weapon_types_.begin(), super_weapon_types_.end(), store.type(lh)) !=
                                              super_weapon_types_.end();
    }
    super_weapon_report(super_weapon);
    // §3.3 engine-loop requests of the tick (BattleRecords::engine_loop_requests, hangar::EngineLoops): mode enter,
    // locomotor services, engines offline / online - start = fade-in, stop = fade-out. HOLSTER_WEAPON / Saber_Throw
    // suppress (0x392410: every engine loop stopped with the request's fade, < 0 = the event's own) / unsuppress (0x393970)
    // and the draw / holster SFX attached to the hero.
    for (const tactical::hangar::EngineLoopRequest& r : rv.tick_records()->engine_loop_requests()) {
        using Op = tactical::hangar::EngineLoopOp;
        const auto id = static_cast<uint64_t>(r.id);
        switch (r.op) {
            case Op::Loop:
                if (r.loop == tactical::hangar::EngineLoop::Idle) game_->set_engine_idle_loop(id, r.start);
                else game_->set_engine_moving_loop(id, r.start);
                break;
            case Op::Suppress: game_->suppress_engine_audio(id, r.fade); break;
            case Op::Unsuppress: game_->clear_engine_audio_suppression(id); break;
            case Op::DrawWeapon:
            case Op::HolsterWeapon: {
                const objects::ObjectHandle h = handle_of(r.id);
                if (!store.alive(h)) break;
                const std::string_view ev =
                    types.get_string(store.type(h), r.op == Op::DrawWeapon ? "SFXEvent_Draw_Weapon" : "SFXEvent_Holster_Weapon");
                if (!ev.empty()) game_->object_sfx(id, ev, store.position(h));
                break;
            }
        }
        ++stats_.engine_loop_requests;
    }
    // legacy docs/re/HARDPOINT_DISABLED.md §9.1: engines back online (an ENGINE hardpoint repaired): idle on (GameAudio::engines_online).
    for (const objects::ObjectId id : rv.tick_records()->engines_restarted()) {
        game_->engines_online(static_cast<uint64_t>(id));
        ++stats_.engine_restarts;
    }
    std::vector<objects::ObjectId> died;
    // #327 t06: the death sounds come from the presentation stream (on_events, UnitDied), which also carries the late and
    // between-tick deaths this list never holds; here only the bookkeeping.
    for (const tactical::combat::DeathEvent& d : rv.deaths()) {
        const objects::ObjectHandle h = handle_of(d.id);
        if (!store.exists(h)) continue;
        died.push_back(static_cast<objects::ObjectId>(d.id));
        combat = combat || store.owner(h) == local_player || owner_of(d.killer) == local_player;
    }
    // #61: the death clones deleted this tick (countdown ended, or removed at once) end their death: Death_SFXEvent_End_Die.
    death_clone_ends(store, types, rv.finished());
    // Objects that left without dying (retreat / hyperspace out finished, silent removal): every attached instance
    // killed at once and the object forgotten; dead ones are forgotten too once gone from the battle.
    std::sort(live.begin(), live.end());
    {
        size_t keep = 0;
        for (const objects::ObjectId sid : spawned_) {  // ascending, as before
            if (std::binary_search(live.begin(), live.end(), sid)) {
                spawned_[keep++] = sid;
                continue;
            }
            game_->object_removed(static_cast<uint64_t>(sid));
            if (std::find(died.begin(), died.end(), sid) == died.end()) ++stats_.removed;
            inaudible_.erase(static_cast<uint64_t>(sid));
            hidden_.erase(static_cast<uint64_t>(sid));
        }
        spawned_.resize(keep);
    }
    // §1.2 step 11: the 2D station-upgrade announcement for the local player (own / ally / enemy).
    for (; upgrades_seen_ < rv.station_upgrades().size(); ++upgrades_seen_) {
        const int32_t o = rv.station_upgrades()[upgrades_seen_].owner;
        const char* ev = o == local_player ? "SFXEvent_Starbase_Upgraded"
                         : (o >= 0 && local_player >= 0 && !rv.is_enemy(local_player, o)) ? "SFXEvent_Starbase_Ally_Upgraded"
                                                                                          : "SFXEvent_Starbase_Enemy_Upgraded";
        faction_sfx(ev);
        ++stats_.station_upgrades;
    }
    // L1_S4_REMAINING §4.1: a unit that actually entered a garrison this tick -> the local faction's
    // SFXEvent_Bunker_Garrisoned [M: played for the local player's own units only].
    for (const sim::BattleRecords::StoryGarrisonEvent& e : rv.tick_records()->story_garrisoned()) {
        const std::string_view line = garrison_line(owner_of(e.unit), local_player);
        if (line.empty()) continue;
        faction_sfx(line);
        ++stats_.garrison_lines;
    }
    // mcx4 t13 (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Bunker_Vacated", garrison eject 0x444dd0): once per unit leaving a
    // garrison, when its owner is the local player: the owner's faction line, attached to the unit (3D at its position).
    if (local_player >= 0 && local_player < static_cast<int32_t>(player_factions_.size()))
        if (const audio::FactionAudio* lf = game_data_->find_faction(player_factions_[static_cast<size_t>(local_player)]))
            for (const sim::BattleRecords::StoryGarrisonEvent& e : rv.tick_records()->story_vacated()) {
                if (owner_of(e.unit) != local_player) continue;
                // ledger: consumes Faction.SFXEvent_Bunker_Vacated
                const std::string_view ev = lf->get("SFXEvent_Bunker_Vacated");
                if (!ev.empty() && game_->impact(ev, position_of(static_cast<uint64_t>(e.unit)))) ++stats_.garrison_lines;
            }
    // Self-destruct countdowns (MCX4_T13_RE_ANSWERS "GameObjectType.Selt_Destruct_SFXEvent_Start_Die", SelfDestructBehavior
    // 0x630950 / 0x630840 / 0x6306f0): while a unit's SELF_DESTRUCT ability is active its type's line plays attached to
    // it, any owner; it stops when the countdown is cancelled or the unit blows up (gone from the battle).
    {
        std::vector<SelfDestructCue> counting;
        for (const objects::ObjectId id : rv.movement_unit_ids()) {
            const objects::ObjectHandle h = store.find(id);
            if (!store.alive(h)) continue;
            const objects::TypeIndex t = store.type(h);
            if (t == objects::kNone || t >= types.size()) continue;
            // ledger: consumes GameObjectType.Selt_Destruct_SFXEvent_Start_Die
            const std::string_view ev = types.get_string(t, "Selt_Destruct_SFXEvent_Start_Die");
            if (ev.empty() || !rv.ability_active(id, tactical::abilities::kSelfDestruct)) continue;
            counting.push_back({static_cast<uint64_t>(id), ev, position_of(static_cast<uint64_t>(id))});
        }
        self_destruct_lines(counting);
    }
    // Super weapon approach (MCX4_T13_RE_ANSWERS "Faction.SpeechEvent_Super_Weapon_Moving_Range_60_Seconds family"): while
    // a TSW arms (state 3) its ETA crossing 60 / 30 / 15 / 5 s plays the highest crossed threshold once; reaching its
    // attack distance (state 4 after 3) plays the moved-into-range line once. The local faction's speech, the _Enemy_
    // form when the local player is hostile to the TSW owner. [M] the first service's ETA is the baseline (no line).
    if (local_player >= 0 && local_player < static_cast<int32_t>(player_factions_.size()))
        if (const audio::FactionAudio* lf = game_data_->find_faction(player_factions_[static_cast<size_t>(local_player)]))
            for (const objects::ObjectId id : rv.movement_unit_ids()) {
                const int32_t s = rv.tsw_state(id);
                if (s < 0) continue;
                const objects::ObjectHandle h = store.find(id);
                if (!store.alive(h)) continue;
                const int32_t o = store.owner(h);
                const bool enemy = o != local_player && o >= 0 && rv.is_enemy(local_player, o);
                TswApproach& a = tsw_approach_[static_cast<int64_t>(id)];
                std::string_view tag;
                if (s == 3) {
                    const Vec3 tp = store.position(h);
                    const float eta = rv.tsw_eta_seconds(id, tactical::Vec3{tp.x, tp.y, tp.z});
                    if (a.arming) {
                        const int32_t t = tsw_threshold_crossed(a.eta, eta);
                        const uint8_t bit = t == 60 ? 1u : t == 30 ? 2u : t == 15 ? 4u : t == 5 ? 8u : 0u;
                        if (bit != 0 && (a.said & bit) == 0) {
                            a.said = static_cast<uint8_t>(a.said | bit);
                            tag = tsw_speech_tag(t, enemy);
                        }
                    }
                    a.arming = true;
                    a.eta = eta;
                } else if (s == 4 && a.arming && !a.in_range) {
                    a.in_range = true;
                    tag = tsw_speech_tag(0, enemy);
                }
                if (!tag.empty())
                    if (const std::string_view ev = lf->get(tag); !ev.empty()) {
                        speech(ev);
                        ++stats_.strike_lines;
                    }
            }
    // Land strikes started (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Bombard_Available family"): a bombing run whose owner is
    // the local player or not hostile to it plays the owner's faction crosstalk attached to the first bomber. A
    // bombardment's SFXEvent_Bombard_Incoming is not played here: retail plays it only from the HUD's bombard click
    // (0x2f6c30 -> 0x5295f0, "GameObjectType.SFXEvent_Bombard_Incoming family"), so the app plays it there (#717).
    if (local_player >= 0)
        for (const sim::BattleRecords::StrikeEvent& e : rv.tick_records()->strike_starts()) {
            if (e.bombard) continue;
            if (e.player < 0 || static_cast<size_t>(e.player) >= player_factions_.size() || e.first_bomber == objects::kNoObjectId) continue;
            if (e.player != local_player && rv.is_enemy(local_player, e.player)) continue;
            const audio::FactionAudio* f = game_data_->find_faction(player_factions_[static_cast<size_t>(e.player)]);
            // ledger: consumes Faction.SFXEvent_Bombing_Run_Begin_Crosstalk
            const std::string_view ev = f ? f->get("SFXEvent_Bombing_Run_Begin_Crosstalk") : std::string_view();
            if (!ev.empty() && game_->object_sfx(static_cast<uint64_t>(e.first_bomber), ev, position_of(static_cast<uint64_t>(e.first_bomber))))
                ++stats_.strike_lines;
        }
    // Turret motor loop (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Turret_Rotating_Loop"): attached, any owner, started
    // when the turret begins to turn and stopped when it stops. [port] the turrets the movement system models
    // (UnitDesc::turret, the Deploys units); a turret pose that changed this tick = turning.
    for (const objects::ObjectId id : rv.movement_unit_ids()) {
        const tactical::movement::UnitView v = rv.movement_view(id);
        const auto [it, fresh] = turret_turn_.try_emplace(static_cast<int64_t>(id));
        TurretTurn& tt = it->second;
        const bool turning = turret_turning(!fresh, tt.yaw, tt.elevation, v.turret_yaw, v.turret_elevation);
        tt.yaw = v.turret_yaw;
        tt.elevation = v.turret_elevation;
        if (turning == tt.playing) continue;
        tt.playing = turning;
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(id));
        if (!store.alive(h)) continue;
        // ledger: consumes GameObjectType.SFXEvent_Turret_Rotating_Loop
        const std::string_view loop = types.get_string(store.type(h), "SFXEvent_Turret_Rotating_Loop");
        if (loop.empty()) continue;
        if (turning) game_->object_sfx(static_cast<uint64_t>(id), loop, store.position(h));
        else game_->stop_object_sfx(static_cast<uint64_t>(id), loop);
    }
    // Ability loops (MCX4_PRES_RE_ANSWERS_2 Q3): while one of the six loop abilities is active, the record's
    // SFXEvent_Special_Ability_Loop runs attached to the user (and to its target for ENERGY_WEAPON / SUPER_LASER, the
    // target the special holds when the loop starts); stopped when the ability ends or the user is gone. Any owner.
    // [port] the event's Play_Count < 0 gate is not checked (every shipped loop event has -1).
    {
        namespace ta = tactical::abilities;
        static constexpr uint8_t kLoopKinds[] = {ta::kTractorBeam, ta::kEnergyWeapon, ta::kRadioactiveContaminate,
                                                 ta::kForceSight, ta::kSuperLaser, ta::kLeechShields};
        for (auto it = ability_loop_.begin(); it != ability_loop_.end();) {  // ends first
            const auto id = static_cast<objects::ObjectId>(it->first.first);
            if (store.alive(store.find(id)) && rv.ability_active(id, it->first.second)) {
                ++it;
                continue;
            }
            game_->stop_object_sfx(static_cast<uint64_t>(id), it->second.event);
            if (it->second.target != 0) game_->stop_object_sfx(it->second.target, it->second.event);
            it = ability_loop_.erase(it);
        }
        for (const objects::ObjectId id : rv.movement_unit_ids())
            for (const uint8_t k : kLoopKinds) {
                if (!rv.ability_active(id, k) || ability_loop_.count({static_cast<int64_t>(id), k})) continue;
                const objects::ObjectHandle h = store.find(id);
                if (!store.alive(h)) continue;
                // ledger: consumes Unit_Ability.SFXEvent_Special_Ability_Loop
                const std::string_view ev = ability_record_line(types, store.type(h), k, "SFXEvent_Special_Ability_Loop");
                if (ev.empty() || !special_ability_loop_user(k)) continue;
                AbilityLoop& l = ability_loop_[{static_cast<int64_t>(id), k}];
                l.event = std::string(ev);
                game_->object_sfx(static_cast<uint64_t>(id), ev, store.position(h));
                if (!special_ability_loop_on_target(k)) continue;
                const ta::ObjectId tg = rv.ability_target(id, k);
                if (tg == ta::kNoObject) continue;
                const objects::ObjectHandle th = store.find(static_cast<objects::ObjectId>(tg));
                if (!store.alive(th)) continue;
                l.target = static_cast<uint64_t>(tg);
                game_->object_sfx(l.target, ev, store.position(th));
            }
    }
    // Summoned / contamination / buzz-droid objects (MCX4_T13_RE_ANSWERS "Tractor_Beam_Attack_Ability.SFXEvent_Unit_Summoned"
    // family): the user's ability element line, attached to the new object (2D when the event is Is_2D). Any owner except
    // Buzz_Droids (the local droid owner only). Once per spawn.
    for (const sim::BattleRecords::SummonSpawn& e : rv.tick_records()->summon_spawns()) {
        const SpawnLine sl = spawn_line(e.ability);
        if (sl.element.empty() || (sl.local_only && (local_player < 0 || e.owner != local_player))) continue;
        const objects::ObjectHandle src = store.find(static_cast<objects::ObjectId>(e.source));
        if (!store.alive(src)) continue;  // [port] a user gone before the spawn: no line
        const objects::TypeIndex st = store.type(src);
        const std::string_view ev = special_line(types, st, sl.element, sl.field);
        if (!ev.empty() && game_->object_sfx(static_cast<uint64_t>(e.spawned), ev, position_of(static_cast<uint64_t>(e.spawned))) != 0)
            ++stats_.ability_lines;
    }
    // Ability toggles (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_GUI_Toggle_Non_Hero_Ability_On family", 0x430270): the
    // issuer's faction list entry for the ability (`ABILITY, SFXEvent` lines), the _Enemy_ variant when the local player
    // is hostile to the issuer; 2D. [M] the auto-deactivation reader 0x42f460 is not modelled.
    if (local_player >= 0)
        for (const sim::BattleRecords::AbilityToggleEvent& e : rv.tick_records()->ability_toggles()) {
            if (e.player < 0 || static_cast<size_t>(e.player) >= player_factions_.size()) continue;
            const audio::FactionAudio* f = game_data_->find_faction(player_factions_[static_cast<size_t>(e.player)]);
            if (!f) continue;
            const bool hostile = e.player != local_player && rv.is_enemy(local_player, e.player);
            const std::vector<std::string> v =
                f->pair_values(toggle_line_tag(e.on, hostile), tactical::abilities::ability_type_info(e.ability).name);
            if (!v.empty() && !v.front().empty() && game_->gui_sfx(v.front())) ++stats_.ability_lines;
        }
    // Start-force re-delivery (MCX4_T13_RE_ANSWERS "Faction.Reinforcements_Selection_SFXEvent family", 0x287e70): the local
    // player's timer expired -> the local faction's line, 2D.
    for (const int32_t p : rv.tick_records()->garrison_redelivered())
        if (p == local_player && local_player >= 0) faction_sfx("Reinforcements_Ready_SFXEvent");  // ledger: consumes Faction.Reinforcements_Ready_SFXEvent
    // Build pads (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Tactical_Object_Building_Started family"): per start / completion /
    // sale, the local builder's / seller's type line (2D), then the owner's faction line for any owner. The start's loop
    // stays attached to the under-construction object until its completion (an under-construction object that dies
    // takes its sounds with it).
    for (const sim::BattleRecords::PadEvent& e : rv.tick_records()->pad_events()) {
        using K = sim::BattleRecords::PadEvent::Kind;
        const PadLine kind = e.kind == K::Started ? PadLine::Started : e.kind == K::Completed ? PadLine::Completed : PadLine::Sold;
        const bool local = local_player >= 0 && e.owner == local_player && (e.kind != K::Started || e.sfx);
        const PadLines l = pad_lines(kind, local);
        if (e.type != objects::kNone && e.type < types.size())
            for (const std::string_view tag : l.type_tags) {
                const std::string_view ev = tag.empty() ? std::string_view() : types.get_string(e.type, tag);
                if (ev.empty()) continue;
                if (game_->gui_sfx(ev)) ++stats_.pad_lines;
                break;
            }
        if (e.kind == K::Completed)
            if (const auto it = pad_loops_.find(static_cast<int64_t>(e.uc)); it != pad_loops_.end()) {
                game_->stop_object_sfx(static_cast<uint64_t>(e.uc), it->second);
                pad_loops_.erase(it);
            }
        const audio::FactionAudio* of = e.owner >= 0 && static_cast<size_t>(e.owner) < player_factions_.size()
                                            ? game_data_->find_faction(player_factions_[static_cast<size_t>(e.owner)])
                                            : nullptr;
        if (!of) continue;
        const std::string_view ev = of->get(l.faction_tag);
        const uint64_t obj = static_cast<uint64_t>(e.object);
        if (!ev.empty() && (e.kind == K::Sold ? game_->impact(ev, e.position) : game_->object_sfx(obj, ev, e.position)))
            ++stats_.pad_lines;
        if (const std::string_view loop = l.loop_tag.empty() ? std::string_view() : of->get(l.loop_tag); !loop.empty()) {
            if (game_->object_sfx(obj, loop, e.position)) ++stats_.pad_lines;
            pad_loops_[static_cast<int64_t>(e.object)] = std::string(loop);
        }
    }
    // HERO_CLASH §3.8: a clash end plays the winner's First_ / Second_Hero_Win_Speech (speech queue).
    {
        const auto ends = rv.hero_clash_ends();
        const tactical::combat::HeroClashData* cd = rv.hero_clash_data();
        if (ends.size() < clash_ends_seen_) clash_ends_seen_ = 0;  // cleared (load / new battle)
        for (; clash_ends_seen_ < ends.size(); ++clash_ends_seen_) {
            const auto& e = ends[clash_ends_seen_];
            const std::string_view line = clash_win_speech(cd, e.entry, e.first_won);
            if (line.empty()) continue;
            speech(line);
            ++stats_.clash_win_speech;
        }
    }
    // #655: a talking clash's conversation lines (TheSpeechConversationManager 0x3225a0 / 0x322400): all speech stops
    // (0x321830(mgr, 1)), then the line is queued. The sim holds the exchange for the line's sample length.
    {
        const auto lines = rv.hero_clash_lines();
        if (lines.size() < clash_lines_seen_) clash_lines_seen_ = 0;  // cleared (load / new battle)
        for (; clash_lines_seen_ < lines.size(); ++clash_lines_seen_) {
            const std::string_view line = clash_conversation_line(lines[clash_lines_seen_].line);
            if (line.empty()) continue;
            if (system_) system_->stop_all_speech();
            speech(line);
            ++stats_.clash_lines;
        }
    }
    // ccpgu t01 (SKIRMISH_SETUP 4.2): the control point domination countdown lines.
    {
        const int32_t timer = rv.control_point_timer(), leader = rv.control_point_leader();
        const std::string_view line =
            control_point_line(cp_timer_, timer, leader, local_player, leader >= 0 && local_player >= 0 && rv.is_enemy(local_player, leader));
        cp_timer_ = timer;
        if (!line.empty()) {
            faction_sfx(line);
            ++stats_.control_point_lines;
        }
    }
    for (const tactical::combat::HitEvent& e : rv.hit_events()) {
        if (e.projectile_desc < rv.combat_data().projectiles.size()) {
            const objects::TypeIndex pt = types.resolve_name(rv.combat_data().projectiles[e.projectile_desc].name);
            // tru1 t08 (TRU1_A_RE_ANSWERS B1): the expiry / commanded paths play the detonation sound only when their
            // lifetime particle exists; a ground hit always plays it.
            const bool silent = e.victim == tactical::combat::kNoObject && !e.ground && pt != objects::kNone &&
                                types.get_string(pt, "Projectile_Lifetime_Detonation_Particle").empty();
            if (pt != objects::kNone && !silent) {
                std::string_view ev = e.armor_reduced ? types.get_string(pt, "Projectile_SFXEvent_Detonate_Reduced_By_Armor") : std::string_view();
                if (ev.empty()) ev = sounds(types, pt).projectile_detonate;
                // #327 t02 (0x4c7050 / 0x4caea0 / 0x4cb070 / 0x4cb280 [H]): every detonation passes the projectile as the
                // sound's parent, so gate 9 tests the projectile type (TEAM / HIDE_WHEN_FOGGED) at the detonation point.
                // [port] the detonation point stands for the projectile's position (a hit's impact point).
                if (!ev.empty() &&
                    game_->impact(ev, v3(e.position), 0, rv.fog_type_hidden(local_player, pt, e.owner, v3(e.position), false)))
                    ++stats_.hits;
            }
        }
        combat = combat || e.owner == local_player || (e.victim != tactical::combat::kNoObject && owner_of(e.victim) == local_player);
    }
    // aud1 t04 (legacy docs/re/AUDIO.md §9.5): a new projectile's fire sound, 3D at the projectile's spawn position (fog test applies):
    // a hardpoint shot plays the hardpoint type's Fire_SFXEvent, else the parent's SFXEvent_Fire; a unit weapon shot the
    // shooter's SFXEvent_Fire. The hardpoint comes from this tick's ShotEvents by projectile serial.
    // trl2 t08 (MCX4_T10_RE_ANSWERS §3, TACTICAL_COMBAT §2 step 11): a shot held by Projectile_Appearance_Delay_Frames
    // (spawn_frame after this frame) plays nothing at the shot; its sound plays on the frame equal to its appearance
    // frame, at the projectile's position then (still the muzzle: it is held there), if the projectile and shooter remain.
    uint32_t max_serial = last_serial_;
    const auto shots = rv.shot_events();
    const uint32_t now = rv.frame();
    for (size_t i = 0; i < rv.projectile_count(); ++i) {
        const tactical::combat::ProjectileView v = rv.projectile(i);
        if (have_serial_ && v.serial <= last_serial_) continue;
        max_serial = std::max(max_serial, v.serial);
        const objects::ObjectHandle sh = handle_of(v.shooter);
        if (store.exists(sh)) {
            int32_t hp = -1;
            for (const tactical::combat::ShotEvent& e : shots)
                if (e.serial == v.serial && e.shooter == v.shooter) {
                    hp = e.hardpoint;
                    break;
                }
            const std::string& hp_fire = hardpoint_fire_sfx(types, rv.combat_data(), hp);
            const std::string_view own_fire = sounds(types, store.type(sh)).fire;
            if (!delayed_shots_.offer({v.serial, v.spawn_frame, v.shooter, hp, hp_fire, std::string(own_fire)}, now))
                weapon_fired(static_cast<uint64_t>(v.shooter), hp_fire, own_fire, v3(v.pos));
        }
        combat = combat || v.owner == local_player;
    }
    last_serial_ = max_serial;
    have_serial_ = true;
    delayed_shots_.take_due(now, [&](const DelayedFireSounds::Shot& d) {
        for (size_t i = 0; i < rv.projectile_count(); ++i) {
            const tactical::combat::ProjectileView v = rv.projectile(i);
            if (v.serial != d.serial) continue;
            if (v.alive) weapon_fired(static_cast<uint64_t>(d.shooter), d.hardpoint_fire, d.shooter_fire, v3(v.pos));
            break;
        }
    });
    tsw_audio(tsw_cues(rv.tick_records()->special_weapon_events(), store), types);  // refix t06
    cue_lines(rv, store, types, local_player);                         // mcx4 t13 batch A
    object_events(battle, store, types, player_factions_);  // abilities, hyperspace, shields (legacy docs/re/AUDIO.md §9.6)
    // aud1 t02 (L1_S4_REMAINING §3.2): the land weather's type and intensity after the tick -> the weather audio manager
    // and the faction's SFXEvent_Weather_Begin / _End lines (GameAudio::set_weather; unchanged values do nothing). Weather
    // off (no scenario, space) = CLEAR at 1.0, as retail's 0x323110(0, 1.0).
    weather(weather_name(rv.weather_active() ? static_cast<uint8_t>(rv.weather_type()) : uint8_t{0}),
            rv.weather_active() ? rv.weather_intensity() : 1.0f, local_player < 0 || rv.weather_affected(local_player));
    // aud1 t08 (legacy docs/re/AUDIO.md §9.8): this tick's hits on the local player's (or a community-property ally's) base objects.
    bool base_hit = false;
    Vec3 base_victim{};  // #479: the radar ping's position
    if (local_player >= 0) {
        using namespace objects;
        if (!base_behaviors_ready_) {
            base_behaviors_ready_ = true;
            base_behaviors_[0] = behavior_type_id("DUMMY_GROUND_STRUCTURE");
            base_behaviors_[1] = behavior_type_id("DUMMY_LAND_BASE_LEVEL_COMPONENT");
            base_behaviors_[2] = behavior_type_id("DUMMY_STAR_BASE");
            base_behaviors_[3] = behavior_type_id("DUMMY_ORBITAL_STRUCTURE");
        }
        const bool space = rv.is_space();
        const BehaviorSet set = space ? BehaviorSet::Space : BehaviorSet::Land;
        for (const tactical::combat::DamageEvent& d : rv.damage_events()) {
            if (base_hit) break;
            const ObjectHandle vh = handle_of(d.victim);
            if (!store.exists(vh) || d.source_owner < 0) continue;
            const TypeIndex vt = store.type(vh);
            const int32_t vo = store.owner(vh);
            const BehaviorTypeId a = base_behaviors_[space ? 2 : 0], b = base_behaviors_[space ? 3 : 1];
            // The object's behaviours in this mode = the generic <Behavior> list plus the mode's own list (shipped bases
            // name DUMMY_GROUND_STRUCTURE / DUMMY_STAR_BASE in the generic one).
            const auto has = [&](BehaviorTypeId id) {
                return id != kNoBehavior && (types.has_behavior(vt, set, id) || types.has_behavior(vt, BehaviorSet::Generic, id));
            };
            const bool is_base = has(a) || has(b);
            const bool ally = vo >= 0 && vo != local_player && !rv.is_enemy(local_player, vo);
            base_hit = base_attacked(is_base, rv.is_enemy(d.source_owner, vo), vo, local_player, ally,
                                     ally && types.get_bool(vt, "Is_Community_Property"));
            if (base_hit) base_victim = store.position(vh);
        }
    }
    if (combat || base_hit) this->combat(combat, base_hit, base_victim);
}

uint32_t GameAudioHost::weapon_fired(uint64_t shooter, std::string_view hardpoint_fire, std::string_view shooter_fire, const Vec3& position) {
    if (!game_) return 0;
    const std::string_view ev = fire_event(hardpoint_fire, shooter_fire);
    const uint32_t id = ev.empty() ? 0u : game_->weapon_fire(shooter, ev, position);
    if (id != 0) ++stats_.fires;
    return id;
}

uint32_t GameAudioHost::animation_sounds(std::span<const AnimSound> list) {
    if (!game_) return 0;
    uint32_t n = 0;
    for (const AnimSound& a : list)
        if (!a.event.empty() && game_->object_sfx(a.object, a.event, a.position) != 0) ++n;
    stats_.anim_sounds += n;
    return n;
}

uint32_t GameAudioHost::self_destruct_lines(std::span<const SelfDestructCue> counting) {
    if (!game_) return 0;
    uint32_t n = 0;
    std::map<int64_t, std::string> now;
    for (const SelfDestructCue& c : counting) {
        if (c.event.empty()) continue;
        const int64_t key = static_cast<int64_t>(c.object);
        if (self_destructs_.find(key) == self_destructs_.end() && game_->object_sfx(c.object, c.event, c.position) != 0) ++n;
        now.emplace(key, std::string(c.event));
    }
    for (const auto& [id, ev] : self_destructs_)
        if (now.find(id) == now.end()) game_->stop_object_sfx(static_cast<uint64_t>(id), ev);
    self_destructs_ = std::move(now);
    stats_.anim_sounds += n;
    return n;
}

uint32_t GameAudioHost::spin_away_deaths(std::span<const SpinDeath> deaths, const objects::GameObjectTypes& types) {
    if (!game_) return 0;
    uint32_t n = 0;
    for (const SpinDeath& d : deaths) {
        if (d.type == objects::kNone || d.type >= types.size() || !spun_.insert(d.object).second) continue;
        // ledger: consumes GameObjectType.Spin_Away_On_Death_SFXEvent_Start_Die
        const std::string_view ev = types.get_string(d.type, "Spin_Away_On_Death_SFXEvent_Start_Die");
        if (!ev.empty() && game_->object_sfx(d.object, ev, d.position) != 0) ++n;
    }
    stats_.anim_sounds += n;
    return n;
}

uint32_t GameAudioHost::unit_died(const objects::GameObjectTypes& types, objects::ObjectId object, objects::TypeIndex type,
                                  const Vec3& position, bool local_owner, int32_t clone_type, uint64_t clone) {
    if (!game_) return 0;
    const std::string_view start =
        clone_type >= 0 && static_cast<size_t>(clone_type) < types.size() ? sounds(types, static_cast<objects::TypeIndex>(clone_type)).death_start
                                                                          : std::string_view();
    const uint32_t id = game_->unit_death(static_cast<uint64_t>(object), start, position, clone);
    const audio::UnitSounds& s = sounds(types, type);
    if (local_owner && !s.unit_lost.empty() && game_->sfx_2d(s.unit_lost) != 0) ++stats_.unit_lost_lines;
    return id;
}

bool GameAudioHost::unit_sighted(const objects::GameObjectTypes& types, objects::TypeIndex type, bool enemy) {
    if (!game_ || type == objects::kNone || type >= types.size()) return false;
    bool played = false;
    // ledger: consumes GameObjectType.Play_SFXEvent_On_Sighting
    if (types.get_bool(type, "Play_SFXEvent_On_Sighting") && spotted_types_.insert(static_cast<int32_t>(type)).second) {
        played = game_->unit_type_spotted(types.raw().types().name[type]) != 0;
    } else if (!enemy_spotted_done_ && enemy) {
        enemy_spotted_done_ = true;
        played = game_->enemy_spotted() != 0;
    }
    if (played) ++stats_.sighting_lines;
    return played;
}

// #61: DeathBehavior's effects 0x58cf90 phase 2 (end of the death sequence): it spawns a Death_Explosions_End entry, stops
// every sound attached to the object (0x2d4250, as phase 0) and plays the type's Death_SFXEvent_End_Die (+0x12e0) - 3D at
// the object's position when Is_3D, else 2D when Is_2D, the Start_Die call of phase 0. Its only caller is 0x58d830, slot 15
// (+0x78) of DeathBehavior's vtable 0x8a2868: the behaviour-detach hook, which 0x3a52f0 calls for every behaviour of an
// object from the object destructor (0x38a310 -> 0x3893e0) and 0x29f270 for the behaviours it strips from a new clone
// (DEATH is attached after that strip). So End_Die plays when a death clone is deleted - after its persistence (an
// AT-AT wreck: 15 s, then Huge_Explosion_Land and Unit_Corvette_Death_SFX), or at once (Remove_Upon_Death / no clip) - and
// it is the CLONE type's tag (shipped: mostly *_Death_Clone types, else the dying type that is its own clone). [port] The port voices the clone on the tick it
// is destroyed (dead until the next frame's flush; retail deletes it at the same frame's flush) or, when the host missed
// that tick, on the first tick it is gone. [M] Nothing when the battle's end drops the clones (the mode pop stops every
// sound, legacy docs/re/AUDIO.md §1.5); the infantry corpse path (no store clone) is not modelled. The
// Death_Explosions_End spawn is the battle's (TacticalBattle::spawn_death_explosion_end, #221).
uint32_t GameAudioHost::death_clone_ends(const objects::ObjectStore& store, const objects::GameObjectTypes& types, bool battle_over) {
    if (!game_) return 0;
    uint32_t n = 0;
    auto end = [&](objects::ObjectId id, const DeathClone& c) {
        if (battle_over) return;
        // ledger: consumes GameObjectType.Death_SFXEvent_End_Die
        if (game_->unit_death(static_cast<uint64_t>(id), sounds(types, c.type).death_end, c.position) != 0) ++n;
    };
    std::map<objects::ObjectId, DeathClone> living;
    std::set<objects::ObjectId> ended;
    for (const objects::ObjectHandle h : store.all_objects()) {
        if ((store.flags(h) & objects::kFlagDeathClone) != objects::kFlagDeathClone) continue;
        const objects::ObjectId id = store.id(h);
        const DeathClone c{store.type(h), store.position(h)};
        if (store.alive(h)) {
            living.emplace(id, c);
            continue;
        }
        ended.insert(id);  // destroyed, waiting for the flush: voiced on the first call that sees it
        if (death_clones_ended_.find(id) == death_clones_ended_.end()) end(id, c);
    }
    for (const auto& [id, c] : death_clones_)  // gone since the last call without being seen dead
        if (living.find(id) == living.end() && ended.find(id) == ended.end()) end(id, c);
    death_clones_ = std::move(living);
    death_clones_ended_ = std::move(ended);
    stats_.death_ends += n;
    return n;
}

void GameAudioHost::weather(std::string_view type, float intensity, bool local_affected) {
    if (game_) game_->set_weather(type, intensity, local_affected);
}

bool GameAudioHost::combat(bool local_involved, bool local_base_attacked, const Vec3& victim) {
    if (!game_ || (!local_involved && !local_base_attacked)) return false;
    audio::CombatEvent ce;
    ce.local_player_involved = local_involved;
    ce.local_base_attacked = local_base_attacked;
    const bool announced = game_->combat(ce);
    ++stats_.combat_notes;
    if (announced) base_pings_.push_back(victim);  // #479: the radar ping shares the announcement's gate
    return announced;
}

void GameAudioHost::cue_lines(const sim::LiveBattleReadView& rv, const objects::ObjectStore& store, const objects::GameObjectTypes& types,
                              int32_t local_player) {
    namespace tcb = tactical::combat;
    const auto type_of = [&](int64_t id) {
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(id));
        return store.exists(h) ? store.type(h) : objects::kNone;
    };
    const auto owner_of = [&](int64_t id) {
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(id));
        return store.exists(h) ? store.owner(h) : -1;
    };
    // Health warnings (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Health_Low_Warning family"): one line per hit that
    // crosses a threshold. The tick's damage events are replayed in order from the health before the tick (the health now
    // plus every hull loss of the tick). [port] a killing hit plays none [L]; 2D.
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
        int64_t attacker = static_cast<int64_t>(d.source);
        if (d.source_is_projectile)
            for (const tcb::HitEvent& h : rv.hit_events())
                if (h.victim == d.victim && h.shooter != tcb::kNoObject) attacker = static_cast<int64_t>(h.shooter);
        const bool local_victim = local_player >= 0 && owner_of(static_cast<int64_t>(d.victim)) == local_player;
        const bool local_attacker = local_player >= 0 && d.source_owner == local_player;
        const std::string_view tag = health_warning_tag(before / max_h, after / max_h, health_low_, health_critical_, local_victim,
                                                        local_attacker);
        if (tag.empty()) continue;
        const objects::TypeIndex t = local_victim ? type_of(static_cast<int64_t>(d.victim)) : type_of(attacker);
        // ledger: consumes GameObjectType.SFXEvent_Health_Low_Warning
        // ledger: consumes GameObjectType.SFXEvent_Health_Critical_Warning
        const std::string_view ev = t != objects::kNone ? types.get_string(t, tag) : std::string_view();
        // ledger: consumes GameObjectType.SFXEvent_Enemy_Damaged_Health_Low_Warning
        // ledger: consumes GameObjectType.SFXEvent_Enemy_Damaged_Health_Critical_Warning
        if (!ev.empty() && game_->gui_sfx(ev)) ++stats_.health_warnings;
    }
    // Tactical production lines: ref2 t02, on_events (the battle reports begin / cancel / complete as presentation events).
    // Battle won / lost HUD line (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Won_Land_Battle family"): once, on the tick the
    // victory is declared. The flags walk the players in index order and stop at the first enemy of the local player
    // owning a TACTICAL_SUPER_WEAPON object, so the own-killer test has only seen lower players by then [H loop, M effect].
    if (const auto victory = rv.victory(); victory && !victory_seen_) {
        victory_seen_ = true;
        // The music change comes first and ignores the silent flag (types 0x0b..0x16 only).
        if (battle_result_gate(victory->type, false)) {
            const auto& info = rv.battle_request()->info;
            const ResultMusic rm = result_music(local_player, victory->player, info.attacker, info.defender);
            if (rm.play && static_cast<size_t>(rm.other) < player_factions_.size())
                battle_end(rm.won, player_factions_[static_cast<size_t>(rm.other)]);
        }
        if (local_player >= 0 && victory->player >= 0 && battle_result_gate(victory->type, victory->silent)) {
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
                    if (!enemy && !hidden_.count(static_cast<uint64_t>(id)) && types.get_bool(t, "Is_Super_Weapon_Killer"))
                        own_killer = true;
                }
            }
            const bool local_won = victory->player == local_player;
            const bool hostile = !local_won && rv.is_enemy(local_player, victory->player);
            const std::string_view line = battle_result_line(local_won, hostile, space, enemy_tsw, own_killer, corruption_mission_);
            // ledger: consumes Faction.SFXEvent_HUD_Won_Land_Battle
            // ledger: consumes Faction.SFXEvent_HUD_Lost_Land_Battle
            if (!line.empty()) {
                faction_sfx(line);
                ++stats_.battle_result_lines;
            }
        }
    }
    // Asteroid damage (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Damaged_By_Asteroid", 0x436920): every hit, any owner,
    // the damaged object's type line attached to it (3D at its position).
    for (const objects::ObjectId id : rv.tick_records()->asteroid_hits()) {
        const objects::TypeIndex t = type_of(static_cast<int64_t>(id));
        if (t == objects::kNone) continue;
        // ledger: consumes GameObjectType.SFXEvent_Damaged_By_Asteroid
        const std::string_view ev = types.get_string(t, "SFXEvent_Damaged_By_Asteroid");
        if (!ev.empty() && game_->impact(ev, position_of(static_cast<uint64_t>(id)))) ++stats_.hits;
    }
    // Special weapons (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Special_Weapon_Ready family"): ready 0x492010 (only while
    // SpecialWeaponsAllowed holds for the owner; an own / friendly weapon's type SFXEvent_Special_Weapon_Ready replaces
    // the faction line) and firing 0x491cd0; the local faction's list entry [Special_Weapon_Target_Action_Index]; 2D.
    if (local_player >= 0 && local_player < static_cast<int32_t>(player_factions_.size()))
        if (const audio::FactionAudio* lf = game_data_->find_faction(player_factions_[static_cast<size_t>(local_player)]))
            for (const tactical::abilities::SpecialWeaponEvent& e : rv.tick_records()->special_weapon_events()) {
                const bool fired = e.kind == tactical::abilities::SwEventKind::Fired;
                if (!fired && e.kind != tactical::abilities::SwEventKind::Ready) continue;
                const int32_t o = owner_of(static_cast<int64_t>(e.id));
                const objects::TypeIndex t = type_of(static_cast<int64_t>(e.id));
                if (o < 0 || t == objects::kNone) continue;
                if (!fired && !rv.special_weapons_allowed(o)) continue;
                const bool own = o == local_player || !rv.is_enemy(local_player, o);
                std::string_view ev;
                // ledger: consumes GameObjectType.SFXEvent_Special_Weapon_Ready
                if (!fired && own) ev = types.get_string(t, "SFXEvent_Special_Weapon_Ready");
                if (ev.empty())
                    ev = nth_field(lf->fields, special_weapon_tag(fired, own), types.get_int(t, "Special_Weapon_Target_Action_Index"));
                if (!ev.empty() && game_->gui_sfx(ev)) ++stats_.special_weapon_lines;
            }
    // Land damage stages (MCX4_T13_RE_ANSWERS "GameObjectType.Land_Damage_SFX"): a damaged object whose stage changed this
    // tick plays the stage's Land_Damage_SFX entry attached to it (3D at its position), any owner. The first hit of an
    // object compares with the full-health stage.
    for (const tcb::DamageEvent& d : rv.damage_events()) {
        const objects::TypeIndex t = type_of(static_cast<int64_t>(d.victim));
        if (t == objects::kNone) continue;
        const std::span<const std::string_view> th = types.get_list(t, "Land_Damage_Thresholds");
        if (th.empty()) continue;
        const float max_h = rv.max_health(d.victim);
        if (!(max_h > 0.0f)) continue;
        const int32_t stage = land_damage_stage(th, std::max(0.0f, rv.health(d.victim)) / max_h);
        auto [it, fresh] = land_damage_stage_.try_emplace(static_cast<int64_t>(d.victim), land_damage_stage(th, 1.0f));
        if (it->second == stage) continue;
        it->second = stage;
        if (stage < 0) continue;
        // ledger: consumes GameObjectType.Land_Damage_SFX
        const std::span<const std::string_view> sfx = types.get_list(t, "Land_Damage_SFX");
        if (static_cast<size_t>(stage) >= sfx.size()) continue;
        const std::string_view ev = ascii_trim(sfx[static_cast<size_t>(stage)]);
        if (ev.empty() || ascii_iequals(ev, "NULL")) continue;
        if (game_->impact(ev, position_of(static_cast<uint64_t>(d.victim)))) ++stats_.land_damage_sfx;
    }
    // #688 (0x636e80 [H]): an infected unit's cough: the type's SFXEvent_Cough_Override (0x2d5320), else the event
    // Unit_Infantry_Coughing by name (0x2d50e0), at the unit (3D), any owner.
    for (const objects::ObjectId id : rv.cough_events()) {
        const objects::TypeIndex t = type_of(static_cast<int64_t>(id));
        if (t == objects::kNone) continue;
        // ledger: consumes GameObjectType.SFXEvent_Cough_Override
        const std::string_view ev = cough_event(types.get_string(t, "SFXEvent_Cough_Override"));
        if (game_->impact(ev, position_of(static_cast<uint64_t>(id)))) ++stats_.coughs;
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
            if (o < 0 || o == local_player || rv.fog_object_hidden(local_player, id, false)) continue;
            if (!sighted_.insert(static_cast<int64_t>(id)).second) continue;
            unit_sighted(types, store.type(h), rv.is_enemy(local_player, o));  // #50 t03
        }
    // Strike availability (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Bombard_Available family"): per manager, every player's
    // available flag is tracked; the first player (index order) whose flag went 0 -> 1 this tick is announced in that
    // player's faction voice, 2D; frame > 0. [port] the flag = bombardment_available / bombing_run_available (gate included).
    if (local_player >= 0 && rv.frame() > 0) {
        const size_t players = player_factions_.size();
        if (strike_avail_.size() < players) strike_avail_.resize(players, 0);
        for (const bool bombard : {true, false}) {
            const uint8_t bit = static_cast<uint8_t>(bombard ? 1u : 2u);
            bool announced = false;
            for (size_t p = 0; p < players; ++p) {
                const int32_t pi = static_cast<int32_t>(p);
                const bool now = bombard ? rv.bombardment_available(pi) : rv.bombing_run_available(pi);
                const bool was = (strike_avail_[p] & bit) != 0;
                strike_avail_[p] = static_cast<uint8_t>(now ? (strike_avail_[p] | bit) : (strike_avail_[p] & ~bit));
                if (!now || was || announced) continue;
                announced = true;
                const audio::FactionAudio* pf = game_data_->find_faction(player_factions_[p]);
                const std::string_view ev =
                    pf ? pf->get(strike_available_tag(bombard, pi == local_player, !rv.is_enemy(local_player, pi))) : std::string_view();
                if (!ev.empty() && game_->gui_sfx(ev)) ++stats_.strike_lines;
            }
        }
    }
    // Gravity control (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Gravity_Control_Generator_On family", legacy docs/re/TRU1_GRAVITY_FIELD.md
    // §1.2): a generator's power change plays the local faction's line, 2D, whoever owns the generator.
    for (const sim::BattleRecords::GravityPowerEvent& e : rv.tick_records()->gravity_power_changes()) {
        // ledger: consumes Faction.SFXEvent_HUD_Gravity_Control_Generator_On
        // ledger: consumes Faction.SFXEvent_HUD_Gravity_Control_Generator_Off
        faction_sfx(e.on ? "SFXEvent_HUD_Gravity_Control_Generator_On" : "SFXEvent_HUD_Gravity_Control_Generator_Off");
        ++stats_.gravity_lines;
    }
    // Tactical pop cap (P4_SIM_SYSTEMS §2.7.3, MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Tactical_Unit_Cap_Reached family"):
    // once each time the local player's room for one more unit turns false; the local faction's line, 2D.
    // #1039: population_cap has a land value now (the HUD's "used/cap"); [port] the line stays space-only, as before, since
    // its land trigger is not traced (a 0/0 story battle would otherwise play it at the start).
    if (local_player >= 0) {
        const float cap = rv.is_space() ? rv.population_cap(local_player) : -1.0f;
        const bool room = unit_room(rv.population_used(local_player), cap);
        if (unit_room_ && !room) {
            faction_sfx("SFXEvent_Tactical_Pop_Cap_Reached");  // ledger: consumes Faction.SFXEvent_Tactical_Pop_Cap_Reached
            ++stats_.pop_cap_lines;
        }
        unit_room_ = room;
    }
    // Base shields (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Base_Shield_Online family"; TRU1_A_RE_ANSWERS Set_State
    // 0x56b540 step 2): a generator's Set_State that changed its on / off state plays the local faction's line, 2D. The
    // previous state is the host's (the first report is the 0 -> 1 / 0 -> 2 evaluation: silent).
    for (const tcb::CombatSystem::BaseShieldSetState& e : rv.base_shield_set_states()) {
        uint8_t& prev = base_shield_state_[static_cast<int64_t>(e.id)];
        const uint8_t was = prev, now = e.on ? 1 : 2;
        prev = now;
        // mcx4 t13 ("GameObjectType.SFXEvent_Powered_Active_Loop", 0x56ac00 / 0x56b540): the generator type's loop runs
        // attached while the shield is on (any owner); started on, stopped off.
        if (was != now)
            if (const objects::TypeIndex gt = type_of(static_cast<int64_t>(e.id)); gt != objects::kNone) {
                // ledger: consumes GameObjectType.SFXEvent_Powered_Active_Loop
                const std::string_view loop = types.get_string(gt, "SFXEvent_Powered_Active_Loop");
                if (!loop.empty()) {
                    if (now == 1) game_->object_sfx(static_cast<uint64_t>(e.id), loop, position_of(static_cast<uint64_t>(e.id)));
                    else game_->stop_object_sfx(static_cast<uint64_t>(e.id), loop);
                }
            }
        if (local_player < 0 || was == 0 || was == now) continue;
        const int32_t o = owner_of(static_cast<int64_t>(e.id));
        if (o < 0) continue;
        faction_sfx(base_shield_line(now == 1, o == local_player || !rv.is_enemy(local_player, o)));
        ++stats_.base_shield_lines;
    }
    // Reinforcement point contested (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Reinforcement_Point_Contested"): local
    // faction, 2D, once per capture attempt (progress restarting from 0).
    if (rv.capture_points_enabled()) {
        static const objects::BehaviorTypeId kPoint = objects::behavior_type_id("REINFORCEMENT_POINT");
        for (size_t i = 0; i < rv.capture_point_count(); ++i) {
            const auto pid = rv.capture_point_at(i);
            const float prog = rv.capture_progress(pid);
            float& prev = point_progress_[static_cast<int64_t>(pid)];
            const float was = prev;
            prev = prog;
            const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(pid));
            const bool rp = store.alive(h) && kPoint != objects::kNoBehavior && store.has_behavior(h, kPoint);
            if (point_contested(rp, rv.capture_owner(pid), local_player, was, prog, rv.capture_pending(pid))) {
                faction_sfx("SFXEvent_HUD_Reinforcement_Point_Contested");  // ledger: consumes Faction.SFXEvent_HUD_Reinforcement_Point_Contested
                ++stats_.control_lines;
            }
        }
    }
    // Base shield absorb (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Base_Shield_Online family", 0x56ba20): a hit the dome
    // absorbed plays the shield owner's faction line, 3D at the hit ([port] the source's position when it still exists,
    // else the generator's). Any owner.
    for (const tcb::DamageEvent& d : rv.damage_events()) {
        if (d.hardpoint != tcb::kHardpointBaseShieldDome || !(d.absorbed > 0.0f)) continue;
        const int32_t o = owner_of(static_cast<int64_t>(d.victim));
        if (o < 0 || static_cast<size_t>(o) >= player_factions_.size()) continue;
        const audio::FactionAudio* f = game_data_->find_faction(player_factions_[static_cast<size_t>(o)]);
        // ledger: consumes Faction.SFXEvent_Base_Shield_Absorb_Damage
        const std::string_view ev = f ? f->get("SFXEvent_Base_Shield_Absorb_Damage") : std::string_view();
        if (ev.empty()) continue;
        const objects::ObjectHandle sh = store.find(static_cast<objects::ObjectId>(d.source));
        const Vec3 at = store.alive(sh) ? store.position(sh) : position_of(static_cast<uint64_t>(d.victim));
        if (game_->impact(ev, at)) ++stats_.base_shield_lines;
    }
    // Retreat begin (MCX4_T13_RE_ANSWERS "Faction.Land_Retreat_Begin_SFXEvent family"): on the tick a retreat countdown
    // starts; 2D. A local retreater first tries its retreating units' SFXEvent_Retreat_Start ([port] the retreater's
    // battle units in id order stand for the coordinator's list). Cancel lines: below.
    if (const int32_t rp = rv.retreating_player(); rp != last_retreater_) {
        last_retreater_ = rp;
        if (rp >= 0 && local_player >= 0) {
            const bool local = rp == local_player;
            bool played = false;
            if (local)
                for (const objects::ObjectId id : rv.movement_unit_ids()) {
                    const objects::ObjectHandle h = store.find(id);
                    if (!store.alive(h) || store.owner(h) != rp) continue;
                    const std::string_view ev = types.get_string(store.type(h), "SFXEvent_Retreat_Start");
                    if (ev.empty()) continue;
                    played = game_->gui_sfx(ev) != 0;
                    break;
                }
            const std::string_view line = retreat_begin_tag(local, !local && rv.is_enemy(local_player, rp), rv.is_space());
            if (!played && !line.empty()) {
                faction_sfx(line);
                played = true;
            }
            if (played) ++stats_.retreat_lines;
        }
    }
    // retreat cancel lines (retreat_cancel_tag); 2D. The type line: the first unit of the retreat list whose
    // type sets SFXEvent_Retreat_Cancel. The space faction line is the retreater's faction's.
    if (local_player >= 0)
        for (const sim::BattleRecords::RetreatCancel& c : rv.tick_records()->retreat_cancels()) {
            const bool local = c.player == local_player, space = rv.is_space();
            bool played = false;
            if (retreat_cancel_type_first(space, local, c.by_player))
                for (const objects::ObjectId id : c.units) {
                    const objects::ObjectHandle h = store.find(id);
                    if (!store.alive(h)) continue;
                    // ledger: consumes GameObjectType.SFXEvent_Retreat_Cancel
                    const std::string_view ev = types.get_string(store.type(h), "SFXEvent_Retreat_Cancel");
                    if (ev.empty()) continue;
                    played = game_->gui_sfx(ev) != 0;
                    break;
                }
            const std::string_view line = retreat_cancel_tag(space, local, c.by_player);
            if (!played && !line.empty()) {
                if (space) {
                    const audio::FactionAudio* f = c.player >= 0 && static_cast<size_t>(c.player) < player_factions_.size()
                                                       ? game_data_->find_faction(player_factions_[static_cast<size_t>(c.player)])
                                                       : nullptr;
                    const std::string_view ev = f ? f->get(line) : std::string_view();
                    played = !ev.empty() && game_->gui_sfx(ev) != 0;
                } else {
                    faction_sfx(line);
                    played = true;
                }
            }
            if (played) ++stats_.retreat_lines;
        }
    // Capture point owner changes (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Tactical_Gain_Friendly_Control family"): the
    // local faction's lists, first entry whose object type is the point's type; 2D. [port] the faction's Is_Neutral is
    // read from its Factions.xml entry.
    if (local_player >= 0 && local_player < static_cast<int32_t>(player_factions_.size())) {
        const audio::FactionAudio* lf = game_data_->find_faction(player_factions_[static_cast<size_t>(local_player)]);
        const auto neutral = [&](int32_t p) {
            if (p < 0 || p >= static_cast<int32_t>(player_factions_.size())) return true;  // no owner: as neutral
            const audio::FactionAudio* f = game_data_->find_faction(player_factions_[static_cast<size_t>(p)]);
            return f && data::parse_bool_or(f->get("Is_Neutral"), false);
        };
        const auto rel_friendly = [&](int32_t p) { return p >= 0 && (p == local_player || !rv.is_enemy(local_player, p)); };
        const auto rel_hostile = [&](int32_t p) { return p >= 0 && p != local_player && rv.is_enemy(local_player, p); };
        for (const sim::BattleRecords::StoryCaptureEvent& e : rv.tick_records()->story_captured()) {
            if (!lf) break;
            const objects::TypeIndex t = type_of(static_cast<int64_t>(e.object));
            if (t == objects::kNone) continue;
            const ControlLines cl = control_lines(rel_friendly(e.old_owner), rel_friendly(e.new_owner), rel_hostile(e.old_owner),
                                                  rel_hostile(e.new_owner), neutral(e.old_owner), neutral(e.new_owner));
            // ledger: consumes Faction.SFXEvent_Tactical_Gain_Friendly_Control
            // ledger: consumes Faction.SFXEvent_Tactical_Lose_Friendly_Control
            for (const std::string_view tag : {cl.friendly, cl.enemy}) {
                // ledger: consumes Faction.SFXEvent_Tactical_Gain_Enemy_Control
                // ledger: consumes Faction.SFXEvent_Tactical_Lose_Enemy_Control
                if (tag.empty()) continue;
                const std::vector<std::string> ev = lf->pair_values(tag, types.raw().types().name[t]);
                if (!ev.empty() && !ev.front().empty() && game_->gui_sfx(ev.front())) ++stats_.control_lines;
            }
        }
    }
    // Hard point losses (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Hardpoint_Destroyed family", 0x386660).
    for (const tcb::HardpointEvent& e : rv.hardpoint_events()) {
        const objects::TypeIndex pt = type_of(static_cast<int64_t>(e.owner));
        if (pt == objects::kNone) continue;
        const auto kind = static_cast<uint8_t>(e.kind);
        bool weapons_left = false;
        for (uint8_t k = 5; k <= 10; ++k) weapons_left = weapons_left || rv.live_hardpoints(e.owner, static_cast<tcb::HardpointKind>(k)) > 0;
        const std::string_view tag =
            hardpoint_lost_tag(kind, local_player >= 0 && owner_of(static_cast<int64_t>(e.owner)) == local_player, e.owner_dying,
                               e.last_of_kind, weapons_left);
        // ledger: consumes GameObjectType.SFXEvent_Hardpoint_All_Weapons_Destroyed
        // ledger: consumes GameObjectType.SFXEvent_Hardpoint_Destroyed
        const std::string_view line = tag.empty() ? std::string_view()
                                      : tag == "SFXEvent_Hardpoint_Destroyed" ? hardpoint_kind_event(types.get_list(pt, tag), kind)
                                                                              : types.get_string(pt, tag);
        if (!line.empty() && game_->gui_sfx(line)) ++stats_.hardpoint_lines;
        // The explosion: the hard point type's Death_Explosion_SFXEvent, 3D at the hard point, any owner; unset -> the
        // Death_Breakoff_Prop type's Death_SFXEvent_Start_Die. The hard point type = the parent's HardPoints entry at the
        // event's index [M].
        const std::span<const std::string_view> hps = types.get_list(pt, "HardPoints");
        const objects::TypeIndex ht = e.index < hps.size() ? types.resolve_name(hps[e.index]) : objects::kNone;
        // ledger: consumes HardPoint.Death_Explosion_SFXEvent
        std::string_view boom = ht != objects::kNone ? types.get_string(ht, "Death_Explosion_SFXEvent") : std::string_view();
        if (boom.empty() && e.breakoff_type >= 0 && static_cast<size_t>(e.breakoff_type) < types.size())
            boom = sounds(types, static_cast<objects::TypeIndex>(e.breakoff_type)).death_start;
        if (boom.empty()) continue;
        tactical::Vec3 hp_pos{};
        const Vec3 at = rv.hardpoint_world(e.owner, static_cast<int32_t>(e.index), hp_pos) ? v3(hp_pos)
                                                                                           : position_of(static_cast<uint64_t>(e.owner));
        // #50 t08: gate 9 tests the hard point's parent ship (0x386660 / 0x384a30 pass it).
        if (game_->impact(boom, at, static_cast<uint64_t>(e.owner))) ++stats_.hardpoint_explosions;
    }
}

const std::string& GameAudioHost::hardpoint_fire_sfx(const objects::GameObjectTypes& types, const tactical::combat::CombatData& cd,
                                                     int32_t hardpoint) {
    static const std::string kNone;
    if (hardpoint < 0 || static_cast<size_t>(hardpoint) >= cd.hardpoints.size()) return kNone;
    auto it = hardpoint_fire_.find(hardpoint);
    if (it == hardpoint_fire_.end()) {
        const objects::TypeIndex t = types.resolve_name(cd.hardpoints[static_cast<size_t>(hardpoint)].name);
        it = hardpoint_fire_.emplace(hardpoint, t != objects::kNone ? std::string(types.get_string(t, "Fire_SFXEvent")) : std::string()).first;
    }
    return it->second;
}

void GameAudioHost::super_weapon_report(bool present) {
    const bool first = !battle_reported_;
    battle_reported_ = true;
    if (game_) game_->set_super_weapon_present(present, first);
}

void GameAudioHost::tsw_audio(std::span<const TswCue> cues, const objects::GameObjectTypes& types) {
    if (!game_) return;
    for (const TswCue& c : cues) {
        if (c.type == objects::kNone || c.type >= types.size()) continue;
        const uint64_t id = static_cast<uint64_t>(c.object);
        const Vec3 p = v3(c.position);
        switch (c.kind) {
            case TswCue::Kind::Firing:
                game_->object_sfx(id, types.get_string(c.type, "TSW_SFXEvent_Activate_Voice"), p);
                game_->object_sfx(id, types.get_string(c.type, "TSW_SFXEvent_Weapon_Power_Up"), p);
                game_->super_weapon_activation(types.get_string(c.type, "TSW_MusicEvent_Activation_Start"));
                ++stats_.tsw_activations;
                break;
            case TswCue::Kind::AttackAnim:
                game_->weapon_fire(id, sounds(types, c.type).fire, p);
                ++stats_.tsw_fires;
                break;
            case TswCue::Kind::PlanetDestroyed:
                game_->unit_death(id, sounds(types, c.type).death_start, p);
                ++stats_.tsw_planet_deaths;
                break;
            case TswCue::Kind::LobChargeup:  // S8 t31
                game_->object_sfx(id, types.get_string(c.type, "Lobbing_Superweapon_SFXEvent_Chargeup"), p);
                ++stats_.lob_chargeups;
                break;
            case TswCue::Kind::LobCharged:
                game_->object_sfx(id, types.get_string(c.type, "Lobbing_Superweapon_SFXEvent_Fire"), p);
                ++stats_.lob_charged;
                break;
        }
    }
}

}  // namespace alamo::game
#endif
