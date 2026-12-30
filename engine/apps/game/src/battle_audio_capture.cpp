#include "alamo/game/battle_audio_capture.hpp"

#include <algorithm>

#include "alamo/audio/game_audio_data.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/hangar/engine_loops.hpp"

namespace alamo::game {
namespace {
Vec3 v3(const tactical::Vec3& v) { return {v.x, v.y, v.z}; }
}  // namespace

GameAudioHost::ObjectMute BattleAudioCapture::Tick::mute(objects::ObjectId id) const {
    if (id == objects::kNoObjectId) return {};
    return GameAudioHost::object_mute(in.script_hidden && in.script_hidden(id), rv.fog_object_hidden(local_player, id, false));
}

BattleAudioCue& BattleAudioCapture::Tick::cue(BattleAudioCue::Call call, objects::ObjectId object, std::string_view event, const Vec3& position,
                                              Counter counted) const {
    BattleAudioCue& c = out.cues.emplace_back();
    c.call = call;
    c.object = static_cast<uint64_t>(object);
    c.event = std::string(event);
    c.position = position;
    c.counted = counted;
    return c;
}

void BattleAudioCapture::Tick::object_sfx(objects::ObjectId object, std::string_view event, const Vec3& position, Counter counted) const {
    if (!event.empty()) cue(BattleAudioCue::Call::ObjectSfx, object, event, position, counted);
}

void BattleAudioCapture::Tick::stop_sfx(objects::ObjectId object, std::string_view event) const {
    cue(BattleAudioCue::Call::StopObjectSfx, object, event, {}, nullptr);
}

void BattleAudioCapture::Tick::point_sfx(std::string_view event, const Vec3& position, Counter counted, bool fogged) const {
    if (!event.empty()) cue(BattleAudioCue::Call::PointSfx, 0, event, position, counted).fogged = fogged;
}

void BattleAudioCapture::Tick::gui(std::string_view event, Counter counted, std::string_view if_refused) const {
    if (event.empty()) std::swap(event, if_refused);
    if (!event.empty()) cue(BattleAudioCue::Call::Gui, 0, event, {}, counted).if_refused = std::string(if_refused);
}

void BattleAudioCapture::Tick::faction(std::string_view faction_tag, Counter counted) const {
    if (!faction_tag.empty()) cue(BattleAudioCue::Call::Faction, 0, faction_tag, {}, counted);
}

void BattleAudioCapture::Tick::speech(std::string_view event, Counter counted) const {
    if (!event.empty()) cue(BattleAudioCue::Call::Speech, 0, event, {}, counted);
}

void BattleAudioCapture::begin(const BattleAudioRules& rules, std::vector<std::string> player_factions) {
    rules_ = rules;
    player_factions_ = std::move(player_factions);
    seen_ = {};
}

const audio::FactionAudio* BattleAudioCapture::faction(int32_t player) const {
    if (!rules_.audio || player < 0 || static_cast<size_t>(player) >= player_factions_.size()) return nullptr;
    const std::string& name = player_factions_[static_cast<size_t>(player)];
    return name.empty() ? nullptr : rules_.audio->find_faction(name);
}

const BattleAudioCapture::TypeSounds& BattleAudioCapture::sounds(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    const auto [it, fresh] = sounds_.try_emplace(t);
    TypeSounds& s = it->second;
    if (!fresh || t >= types.size()) return s;
    s.unit = GameAudioHost::type_sounds(types, t);
    s.shields_down = ascii_trim(types.get_string(t, "SFXEvent_Shields_Go_Down"));
    s.shields_up = ascii_trim(types.get_string(t, "SFXEvent_Shields_Go_Back_Up"));
    // ledger: consumes GameObjectType.SFXEvent_Turret_Rotating_Loop
    s.turret_loop = types.get_string(t, "SFXEvent_Turret_Rotating_Loop");
    // ledger: consumes GameObjectType.Selt_Destruct_SFXEvent_Start_Die
    s.self_destruct = types.get_string(t, "Selt_Destruct_SFXEvent_Start_Die");
    for (size_t i = 0; i < kLoopAbilities.size(); ++i) {
        // ledger: consumes Unit_Ability.SFXEvent_Special_Ability_Loop
        s.ability_loops[i] = GameAudioHost::ability_record_line(types, t, kLoopAbilities[i], "SFXEvent_Special_Ability_Loop");
        s.has_ability_loop = s.has_ability_loop || !s.ability_loops[i].empty();
    }
    return s;
}

BattleAudioTickBatch BattleAudioCapture::tick(const sim::BattleReadView& rv, const objects::ObjectStore& store,
                                              const objects::GameObjectTypes& types, const BattleAudioCaptureInput& input) {
    BattleAudioTickBatch out;
    const Tick tick{rv, store, types, input, input.local_player, out};
    out.tick = rv.frame();
    out.local_player = input.local_player;
    out.retreating_player = rv.retreating_player();
    // aud1 t02 (L1_S4_REMAINING §3.2): the land weather's type and intensity after the tick -> the weather audio manager
    // and the faction's SFXEvent_Weather_Begin / _End lines (GameAudio::set_weather; unchanged values do nothing). Weather
    // off (no scenario, space) = CLEAR at 1.0, as retail's 0x323110(0, 1.0).
    if (rv.weather_active()) {
        out.weather = GameAudioHost::weather_name(static_cast<uint8_t>(rv.weather_type()));
        out.weather_intensity = rv.weather_intensity();
    }
    out.weather_affects_local = input.local_player < 0 || rv.weather_affected(input.local_player);
    const bool again = seen_.frame == rv.frame();
    seen_.frame = rv.frame();
    out.advance_sim_tick = input.advance_sim_tick && !again;
    units(tick);
    if (again) return out;

    if (input.presentation_events) out.presentation_events = *input.presentation_events;
    animation(tick);
    if (rv.tick_records()) {
        engine_loops(tick);
        out.tsw_cues = tsw_cues(rv.tick_records()->special_weapon_events(), store);
    }
    death_clone_ends(tick);
    turret_loops(tick);
    ability_loops(tick);
    projectile_hits(tick);
    weapon_fire(tick);
    abilities(tick);
    shields(tick);
    base_attacked(tick);
    clash_speech(tick);
    damage_lines(tick);
    result_lines(tick);
    base_shields(tick);
    hardpoint_losses(tick);
    if (rv.tick_records()) {
        hyperspace(tick);
        unit_lines(tick);
        strike_lines(tick);
        ability_lines(tick);
        build_pads(tick);
        control_lines(tick);
        retreat_lines(tick);
    }
    for (const tactical::combat::DeathEvent& d : rv.deaths())
        if (store.exists(store.find(d.id)) && (tick.owner_of(d.id) == input.local_player || tick.owner_of(d.killer) == input.local_player))
            out.combat_involved = true;
    // #2269: periodically prune flushed/gone object IDs from per-battle tracking maps.
    if ((rv.frame() & 63u) == 0u) {
        const auto gone_kv = [&store](const auto& kv) { return !store.exists(store.find(kv.first)); };
        const auto gone_id = [&store](objects::ObjectId id) { return !store.exists(store.find(id)); };
        std::erase_if(seen_.shield_up, gone_kv);
        std::erase_if(seen_.turrets, gone_kv);
        std::erase_if(seen_.tsw_approach, gone_kv);
        std::erase_if(seen_.pad_loops, gone_kv);
        std::erase_if(seen_.base_shield_on, gone_kv);
        std::erase_if(seen_.point_progress, gone_kv);
        std::erase_if(seen_.sighted, gone_id);
        std::erase_if(seen_.land_damage_stage, gone_kv);
    }
    return out;
}

// The battle's units: their positions, whether the local player hears them (object_mute) and whether they move.
// STATION_HANGARS_SOUND §3: every locomotor service reports moving (the sim's test: speed > 0 and >= 1.1 x
// SpaceIdleMovementSpeed), outside hyperspace states.
void BattleAudioCapture::units(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    if (!super_weapon_types_ready_ && rules_.audio) {  // legacy docs/re/AUDIO.md §2.3: the factions' Faction_Super_Weapon types
        super_weapon_types_ready_ = true;
        for (const audio::FactionAudio& f : rules_.audio->factions())
            if (const objects::TypeIndex t = types.resolve_name(f.get("Faction_Super_Weapon")); t != objects::kNone)
                super_weapon_types_.push_back(t);
    }
    // [port] any owner: only the Empire names a Faction_Super_Weapon (Death_Star) in shipped data.
    const auto super_weapon = [&](objects::ObjectHandle h) {
        return store.alive(h) && std::find(super_weapon_types_.begin(), super_weapon_types_.end(), store.type(h)) != super_weapon_types_.end();
    };
    out.super_weapon_present = super_weapon(store.find(rv.lead_object()));  // the spawned super weapon (§4.8 lead object)
    for (const objects::ObjectId id : rv.movement_unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) continue;
        out.super_weapon_present = out.super_weapon_present || super_weapon(h);
        const GameAudioHost::ObjectMute m = tick.mute(id);
        CapturedAudioObject& obj = out.objects.emplace_back();
        obj.id = id;
        obj.type = store.type(h);
        obj.owner = store.owner(h);
        obj.position = store.position(h);
        obj.visible = !m.hidden;
        obj.inaudible = m.inaudible;
        obj.hyperspace_departing = rv.hyperspace_departing(id);
        obj.moving = !obj.hyperspace_departing && rv.engine_moving(rv.movement_speed(id));
        // Self-destruct countdowns (MCX4_T13_RE_ANSWERS "GameObjectType.Selt_Destruct_SFXEvent_Start_Die", SelfDestructBehavior
        // 0x630950 / 0x630840 / 0x6306f0): the line plays while the unit's SELF_DESTRUCT ability is active, any owner.
        if (const std::string& line = sounds(types, obj.type).self_destruct;
            !line.empty() && rv.ability_active(id, tactical::abilities::kSelfDestruct))
            obj.self_destruct_event = line;
    }
}

void BattleAudioCapture::animation(const Tick& tick) {
    for (const GameAudioHost::AnimSound& a : tick.in.anim_sounds) {
        if (a.event.empty()) continue;
        const auto id = static_cast<objects::ObjectId>(a.object);
        const GameAudioHost::ObjectMute m = tick.mute(id);
        tick.out.anim_sounds.push_back({a.object, std::string(a.event), tick.position_of(id, a.position), !m.hidden, m.inaudible});
    }
    for (const GameAudioHost::SpinDeath& s : tick.in.spin_deaths) tick.out.spin_deaths.push_back({s.object, s.type, s.position});
}

// §3.3 engine-loop requests of the tick (BattleRecords::engine_loop_requests, hangar::EngineLoops): mode enter,
// locomotor services, engines offline / online - start = fade-in, stop = fade-out. HOLSTER_WEAPON / Saber_Throw
// suppress (0x392410: every engine loop stopped with the request's fade, < 0 = the event's own) / unsuppress (0x393970)
// and the draw / holster SFX attached to the hero.
void BattleAudioCapture::engine_loops(const Tick& tick) {
    using Call = BattleAudioCue::Call;
    const auto& [rv, store, types, in, local_player, out] = tick;
    for (const tactical::hangar::EngineLoopRequest& r : rv.tick_records()->engine_loop_requests()) {
        using Op = tactical::hangar::EngineLoopOp;
        switch (r.op) {
            case Op::Loop:
                tick.cue(r.loop == tactical::hangar::EngineLoop::Idle ? Call::EngineIdle : Call::EngineMoving, r.id).on = r.start;
                break;
            case Op::Suppress: tick.cue(Call::EngineSuppress, r.id).seconds = r.fade; break;
            case Op::Unsuppress: tick.cue(Call::EngineUnsuppress, r.id); break;
            case Op::DrawWeapon:
            case Op::HolsterWeapon: {
                const objects::ObjectHandle h = store.find(r.id);
                if (!store.alive(h)) break;
                tick.object_sfx(r.id, types.get_string(store.type(h), r.op == Op::DrawWeapon ? "SFXEvent_Draw_Weapon" : "SFXEvent_Holster_Weapon"),
                                store.position(h));
                break;
            }
        }
    }
    // legacy docs/re/HARDPOINT_DISABLED.md §9.1: engines back online (an ENGINE hardpoint repaired): idle on (GameAudio::engines_online).
    for (const objects::ObjectId id : rv.tick_records()->engines_restarted())
        tick.cue(Call::EnginesOnline, id);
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
void BattleAudioCapture::death_clone_ends(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    auto end = [&](objects::ObjectId id, const Seen::DeathClone& c) {
        if (rv.finished()) return;
        // ledger: consumes GameObjectType.Death_SFXEvent_End_Die
        const std::string_view ev = sounds(types, c.type).unit.death_end;
        tick.cue(BattleAudioCue::Call::DeathEnd, id, ev, c.position, &GameAudioStats::death_ends).fogged =
            rv.fog_object_hidden(local_player, id, false);
    };
    std::map<objects::ObjectId, Seen::DeathClone> living;
    std::set<objects::ObjectId> ended;
    for (const objects::ObjectHandle h : store.all_objects()) {
        if ((store.flags(h) & objects::kFlagDeathClone) != objects::kFlagDeathClone) continue;
        const objects::ObjectId id = store.id(h);
        const Seen::DeathClone c{store.type(h), store.position(h)};
        if (store.alive(h)) {
            living.emplace(id, c);
            continue;
        }
        ended.insert(id);  // destroyed, waiting for the flush: voiced on the first call that sees it
        if (!seen_.death_clones_ended.contains(id)) end(id, c);
    }
    for (const auto& [id, c] : seen_.death_clones)  // gone since the last call without being seen dead
        if (!living.contains(id) && !ended.contains(id)) end(id, c);
    seen_.death_clones = std::move(living);
    seen_.death_clones_ended = std::move(ended);
}

void BattleAudioCapture::turret_loops(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Turret motor loop (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Turret_Rotating_Loop"): attached, any owner, started
    // when the turret begins to turn and stopped when it stops. [port] the turrets the movement system models
    // (UnitDesc::turret, the Deploys units); a turret pose that changed this tick = turning.
    for (const objects::ObjectId id : rv.movement_unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) continue;
        const std::string& loop = sounds(types, store.type(h)).turret_loop;
        if (loop.empty()) continue;
        const tactical::movement::UnitView v = rv.movement_view(id);
        const auto [it, fresh] = seen_.turrets.try_emplace(id);
        Seen::TurretTurn& tt = it->second;
        const bool turning = GameAudioHost::turret_turning(!fresh, tt.yaw, tt.elevation, v.turret_yaw, v.turret_elevation);
        tt.yaw = v.turret_yaw;
        tt.elevation = v.turret_elevation;
        if (turning == tt.playing) continue;
        tt.playing = turning;
        if (turning) tick.object_sfx(id, loop, store.position(h));
        else tick.stop_sfx(id, loop);
    }
}

void BattleAudioCapture::ability_loops(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Ability loops (MCX4_PRES_RE_ANSWERS_2 Q3): while one of the six loop abilities is active, the record's
    // SFXEvent_Special_Ability_Loop runs attached to the user (and to its target for ENERGY_WEAPON / SUPER_LASER, the
    // target the special holds when the loop starts); stopped when the ability ends or the user is gone. Any owner.
    // [port] the event's Play_Count < 0 gate is not checked (every shipped loop event has -1).
    for (auto it = seen_.ability_loops.begin(); it != seen_.ability_loops.end();) {  // ends first
        const auto id = it->first.first;
        if (store.alive(store.find(id)) && rv.ability_active(id, it->first.second)) {
            ++it;
            continue;
        }
        tick.stop_sfx(id, it->second.event);
        if (it->second.target != objects::kNoObjectId) tick.stop_sfx(it->second.target, it->second.event);
        it = seen_.ability_loops.erase(it);
    }
    for (const objects::ObjectId id : rv.movement_unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) continue;
        const TypeSounds& lines = sounds(types, store.type(h));
        if (!lines.has_ability_loop) continue;
        for (size_t i = 0; i < kLoopAbilities.size(); ++i) {
            const uint8_t k = kLoopAbilities[i];
            const std::string& ev = lines.ability_loops[i];
            if (ev.empty() || !rv.ability_active(id, k)) continue;
            const auto [loop, starts] = seen_.ability_loops.try_emplace({id, k});
            if (!starts) continue;
            loop->second.event = ev;
            tick.object_sfx(id, ev, store.position(h));
            if (!GameAudioHost::special_ability_loop_on_target(k)) continue;
            const objects::ObjectId tg = rv.ability_target(id, k);
            const objects::ObjectHandle th = store.find(tg);
            if (tg == objects::kNoObjectId || !store.alive(th)) continue;
            loop->second.target = tg;
            tick.object_sfx(tg, ev, store.position(th));
        }
    }
}

void BattleAudioCapture::projectile_hits(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    for (const tactical::combat::HitEvent& e : rv.hit_events()) {
        if (e.projectile_desc < rv.combat_data().projectiles.size()) {
            const objects::TypeIndex pt = types.resolve_name(rv.combat_data().projectiles[e.projectile_desc].name);
            // tru1 t08 (TRU1_A_RE_ANSWERS B1): the expiry / commanded paths play the detonation sound only when their
            // lifetime particle exists; a ground hit always plays it.
            const bool silent = e.victim == tactical::combat::kNoObject && !e.ground && pt != objects::kNone &&
                                types.get_string(pt, "Projectile_Lifetime_Detonation_Particle").empty();
            if (pt != objects::kNone && !silent) {
                std::string_view ev = e.armor_reduced ? types.get_string(pt, "Projectile_SFXEvent_Detonate_Reduced_By_Armor") : std::string_view();
                if (ev.empty()) ev = sounds(types, pt).unit.projectile_detonate;
                // #327 t02 (0x4c7050 / 0x4caea0 / 0x4cb070 / 0x4cb280 [H]): every detonation passes the projectile as the
                // sound's parent, so gate 9 tests the projectile type (TEAM / HIDE_WHEN_FOGGED) at the detonation point.
                // [port] the detonation point stands for the projectile's position (a hit's impact point).
                tick.point_sfx(ev, v3(e.position), &GameAudioStats::hits,
                               rv.fog_type_hidden(local_player, pt, e.owner, v3(e.position), false));
            }
        }
        if (e.owner == local_player || (e.victim != tactical::combat::kNoObject && tick.owner_of(e.victim) == local_player))
            tick.out.combat_involved = true;
    }
}

void BattleAudioCapture::weapon_fire(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // aud1 t04 (legacy docs/re/AUDIO.md §9.5): a new projectile's fire sound, 3D at the projectile's spawn position (fog test applies):
    // a hardpoint shot plays the hardpoint type's Fire_SFXEvent, else the parent's SFXEvent_Fire; a unit weapon shot the
    // shooter's SFXEvent_Fire. The hardpoint comes from this tick's ShotEvents by projectile serial.
    // trl2 t08 (MCX4_T10_RE_ANSWERS §3, TACTICAL_COMBAT §2 step 11): a shot held by Projectile_Appearance_Delay_Frames
    // (spawn_frame after this frame) plays nothing at the shot; its sound plays on the frame equal to its appearance
    // frame, at the projectile's position then (still the muzzle: it is held there), if the projectile and shooter remain.
    const auto fired = [&](objects::ObjectId shooter, std::string_view hardpoint_fire, std::string_view shooter_fire, const Vec3& at) {
        const std::string_view ev = GameAudioHost::fire_event(hardpoint_fire, shooter_fire);
        if (ev.empty()) return;
        tick.cue(BattleAudioCue::Call::WeaponFire, shooter, ev, at, &GameAudioStats::fires).fogged =
            rv.fog_object_hidden(local_player, shooter, false);
    };
    uint32_t max_serial = seen_.shot_serial;
    const auto shots = rv.shot_events();
    const uint32_t now = rv.frame();
    for (size_t i = 0; i < rv.projectile_count(); ++i) {
        const tactical::combat::ProjectileView v = rv.projectile(i);
        if (seen_.shots && v.serial <= seen_.shot_serial) continue;
        max_serial = std::max(max_serial, v.serial);
        const objects::ObjectHandle sh = store.find(v.shooter);
        if (store.exists(sh)) {
            int32_t hp = -1;
            for (const tactical::combat::ShotEvent& e : shots)
                if (e.serial == v.serial && e.shooter == v.shooter) {
                    hp = e.hardpoint;
                    break;
                }
            const std::string_view hp_fire = rv.hardpoint_fire_sfx(hp);
            const std::string_view own_fire = sounds(types, store.type(sh)).unit.fire;
            if (!seen_.delayed_shots.offer({v.serial, v.spawn_frame, v.shooter, hp, std::string(hp_fire), std::string(own_fire)}, now))
                fired(v.shooter, hp_fire, own_fire, v3(v.pos));
        }
        if (v.owner == local_player) tick.out.combat_involved = true;
    }
    seen_.shot_serial = max_serial;
    seen_.shots = true;
    seen_.delayed_shots.take_due(now, [&](const DelayedFireSounds::Shot& d) {
        for (size_t i = 0; i < rv.projectile_count(); ++i) {
            const tactical::combat::ProjectileView v = rv.projectile(i);
            if (v.serial != d.serial) continue;
            if (v.alive) fired(d.shooter, d.hardpoint_fire, d.shooter_fire, v3(v.pos));
            break;
        }
    });
}

void BattleAudioCapture::abilities(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Abilities: EffectOn = the activation presentation (light, particle, sound), event order (the kept copy).
    // Read from activation_events() after the last serial voiced (the battle clears events() inside its tick); a smaller
    // newest serial: a new system, start over.
    const auto log = rv.ability_activations();
    if (!log.empty() && log.back().serial < seen_.activation) seen_.activation = 0;
    for (const tactical::abilities::AbilityActivation& e : log) {
        if (e.serial <= seen_.activation) continue;
        seen_.activation = e.serial;
        const objects::ObjectHandle h = store.find(e.id);
        if (!store.alive(h)) continue;
        const objects::TypeIndex type = store.type(h);
        const auto [sfx, fresh] = ability_sfx_.try_emplace({type, e.type});
        if (fresh) sfx->second = GameAudioHost::ability_sfx(types, type, e.type);
        // [port] An Is_2D event plays 2D attached to the object (GameAudio::object_sfx) where retail plays it 2D unattached
        // (0x2d5290): the same sound, only stopped with the object.
        tick.object_sfx(e.id, sfx->second.activate, store.position(h), &GameAudioStats::object_sfx);
        if (const objects::ObjectHandle th = store.find(e.target); store.alive(th))
            tick.object_sfx(e.target, sfx->second.target_affected, store.position(th), &GameAudioStats::object_sfx);
        // mcx4 t13 (MCX4_T13_RE_ANSWERS "Unit_Ability.SFXEvent_Target_Ability", 0x3a3e20): attached to the unit, any owner.
        if (GameAudioHost::plays_target_ability_line(e.type))
            // ledger: consumes Unit_Ability.SFXEvent_Target_Ability
            tick.object_sfx(e.id, GameAudioHost::unit_ability_line(types, type, e.type, "SFXEvent_Target_Ability"), store.position(h),
                            &GameAudioStats::ability_lines);
    }
    // mcx4 t13 (MCX4_T13_RE_ANSWERS "Laser_Defense_Ability.Zap_SFXEvent", "Tactical_Bribe_Ability.SFXEvent_Success
    // family"): a laser-defense zap, a refused bribe and a paid bribe play the ability's line attached to the user; any owner.
    for (const tactical::abilities::AbilityEvent& e : rv.ability_events()) {
        using K = tactical::abilities::AbilityEventKind;
        if (e.kind == K::StealthRevealed) {  // #67 t02: by name, 2D, any owner (0x592ae0 -> 0x2d5010)
            tick.cue(BattleAudioCue::Call::StealthReveal, e.id);
            continue;
        }
        std::string_view element, field;
        if (e.kind == K::Zap) {
            element = "Laser_Defense_Ability";
            field = "Zap_SFXEvent";  // ledger: consumes Laser_Defense_Ability.Zap_SFXEvent
        } else if (e.kind == K::BribeRefused) {
            element = "Tactical_Bribe_Ability";
            field = "SFXEvent_Fail";  // ledger: consumes Tactical_Bribe_Ability.SFXEvent_Fail
        } else if (e.kind == K::BribeApplied) {
            element = "Tactical_Bribe_Ability";
            field = "SFXEvent_Success";  // ledger: consumes Tactical_Bribe_Ability.SFXEvent_Success
        } else {
            continue;
        }
        const objects::ObjectHandle h = store.find(e.id);
        if (!store.alive(h)) continue;
        const std::string_view ev = GameAudioHost::special_line(types, store.type(h), element, field);
        tick.object_sfx(e.id, ev, store.position(h), &GameAudioStats::ability_lines);
    }
}

void BattleAudioCapture::hyperspace(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    const sim::BattleRecords& rec = *rv.tick_records();
    // Hyperspace: the battle's append-only log from our cursor (a shorter log = a new battle or a load). An Arrive of a
    // reinforcement held in hyperspace (LINK_TACTICAL Param9 = 2) is logged only after the script's Resume_Hyperspace_In
    // clears the hold (TacticalBattle::arrival_held; L1_S4_REMAINING §3.4, 0x543570):
    // binding-consumer: Resume_Hyperspace_In (legacy docs/re/MCX6_T05_CINEMATIC_BINDINGS.md §6)
    const std::span<const sim::BattleRecords::HyperspaceSfx> log = rec.hyperspace_sfx();
    if (log.size() < seen_.hyperspace) seen_.hyperspace = 0;
    for (; seen_.hyperspace < log.size(); ++seen_.hyperspace) {
        const sim::BattleRecords::HyperspaceSfx& r = log[seen_.hyperspace];
        const audio::FactionAudio* f = faction(r.owner);
        if (r.kind == sim::BattleRecords::HyperspaceSfx::Kind::Arrive) {
            tick.object_sfx(r.id, f ? f->get("SFXEvent_Arrive_From_Hyperspace") : std::string_view(), r.position, &GameAudioStats::object_sfx);
        } else {
            const std::string_view type_ev =
                r.type < types.size() ? ascii_trim(types.get_string(r.type, "SFXEvent_Retreat_Engines_Jump")) : std::string_view();
            tick.point_sfx(GameAudioHost::departure_sfx(type_ev, f ? f->get("SFXEvent_Exit_Into_Hyperspace") : std::string_view()), r.position,
                           &GameAudioStats::object_sfx);
        }
    }
}

void BattleAudioCapture::shields(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Shields (0x549810): down on the fall to 0 points, back up on the first regen above 0; only types with a tag.
    for (size_t i = 0; i < rv.combat_unit_count(); ++i) {
        const tactical::combat::ObjectId cid = rv.combat_unit_at(i);
        const objects::ObjectHandle h = store.find(cid);
        if (!store.alive(h)) continue;
        const TypeSounds& lines = sounds(types, store.type(h));
        if (lines.shields_down.empty() && lines.shields_up.empty()) continue;
        const float fraction = rv.shield_fraction(cid);
        const auto [up, first] = seen_.shield_up.try_emplace(cid, fraction > 0.0f);
        const int tr = GameAudioHost::shield_transition(first ? -1 : up->second, fraction);
        up->second = fraction > 0.0f;
        if (tr == 0) continue;
        tick.object_sfx(cid, tr == 1 ? lines.shields_down : lines.shields_up, store.position(h), &GameAudioStats::object_sfx);
    }
}

void BattleAudioCapture::base_attacked(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // aud1 t08 (legacy docs/re/AUDIO.md §9.8): this tick's hits on the local player's (or a community-property ally's) base objects.
    using namespace objects;
    if (local_player < 0) return;
    static const BehaviorTypeId kBase[4] = {
        behavior_type_id("DUMMY_GROUND_STRUCTURE"), behavior_type_id("DUMMY_LAND_BASE_LEVEL_COMPONENT"),
        behavior_type_id("DUMMY_STAR_BASE"), behavior_type_id("DUMMY_ORBITAL_STRUCTURE")};
    const bool space = rv.is_space();
    const BehaviorSet set = space ? BehaviorSet::Space : BehaviorSet::Land;
    for (const tactical::combat::DamageEvent& d : rv.damage_events()) {
        const ObjectHandle vh = store.find(d.victim);
        if (!store.exists(vh) || d.source_owner < 0) continue;
        const TypeIndex vt = store.type(vh);
        const int32_t vo = store.owner(vh);
        const bool is_base = types.object_has_behavior(vt, set, kBase[space ? 2 : 0]) || types.object_has_behavior(vt, set, kBase[space ? 3 : 1]);
        const bool ally = vo >= 0 && vo != local_player && !rv.is_enemy(local_player, vo);
        if (!GameAudioHost::base_attacked(is_base, rv.is_enemy(d.source_owner, vo), vo, local_player, ally,
                                          ally && types.get_bool(vt, "Is_Community_Property")))
            continue;
        tick.out.base_attacked = true;
        tick.out.base_victim = store.position(vh);  // #479: the radar ping's position
        return;
    }
}

}  // namespace alamo::game
