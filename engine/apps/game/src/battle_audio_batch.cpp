#include "alamo/game/battle_audio_batch.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include "alamo/audio/game_audio.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::game {

size_t BattleAudioTickBatch::owned_bytes() const {
    size_t n = sizeof(BattleAudioTickBatch);
    n += objects.size() * sizeof(CapturedAudioObject);
    for (const auto& o : objects) n += o.self_destruct_event.size();
    n += anim_sounds.size() * sizeof(CapturedAnimSound);
    for (const auto& a : anim_sounds) n += a.event.size();
    n += spin_deaths.size() * sizeof(CapturedSpinDeath);
    n += engine_loops.size() * sizeof(CapturedEngineLoopCue);
    for (const auto& e : engine_loops) n += e.weapon_event.size();
    n += engines_restarted.size() * sizeof(uint64_t);
    n += weapon_fires.size() * sizeof(CapturedWeaponFireCue);
    for (const auto& f : weapon_fires) n += f.hardpoint_fire.size() + f.shooter_fire.size();
    n += impacts.size() * sizeof(CapturedImpactCue);
    for (const auto& i : impacts) n += i.event.size();
    n += tsw_cues.size() * sizeof(TswCue);
    return n;
}

uint32_t BattleAudioTickBatch::cue_count() const {
    return static_cast<uint32_t>(anim_sounds.size() + spin_deaths.size() + engine_loops.size() +
                                 engines_restarted.size() + weapon_fires.size() + impacts.size() +
                                 tsw_cues.size() + presentation_events.size() +
                                 ((combat_involved || base_attacked) ? 1u : 0u));
}

uint64_t BattleAudioTickBatch::deterministic_digest() const {
    auto mix = [](uint64_t h, uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
        return h;
    };
    auto mix_f = [&](uint64_t h, float f) {
        uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        return mix(h, bits);
    };
    auto mix_s = [&](uint64_t h, std::string_view sv) {
        h = mix(h, sv.size());
        for (const char c : sv) h = mix(h, static_cast<uint8_t>(c));
        return h;
    };
    uint64_t h = 14695981039346656037ull;
    h = mix(h, tick);
    h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(local_player)));
    h = mix(h, (combat_involved ? 1ull : 0ull) | (base_attacked ? 2ull : 0ull) |
                   (super_weapon_present ? 4ull : 0ull));
    h = mix(h, anim_sounds.size());
    for (const CapturedAnimSound& a : anim_sounds) {
        h = mix(h, a.object);
        h = mix_s(h, a.event);
        h = mix(h, (a.visible ? 1ull : 0ull) | (a.inaudible ? 2ull : 0ull));
    }
    h = mix(h, spin_deaths.size());
    for (const CapturedSpinDeath& d : spin_deaths) {
        h = mix(h, d.object);
        h = mix(h, d.type);
    }
    h = mix(h, engine_loops.size());
    for (const CapturedEngineLoopCue& e : engine_loops) {
        h = mix(h, e.object);
        h = mix(h, static_cast<uint64_t>(e.op));
        h = mix(h, static_cast<uint64_t>(e.loop));
        h = mix(h, e.start ? 1ull : 0ull);
        h = mix_s(h, e.weapon_event);
    }
    h = mix(h, engines_restarted.size());
    for (const uint64_t id : engines_restarted) h = mix(h, id);
    h = mix(h, weapon_fires.size());
    for (const CapturedWeaponFireCue& w : weapon_fires) {
        h = mix(h, w.shooter);
        h = mix_s(h, w.hardpoint_fire);
        h = mix_s(h, w.shooter_fire);
        h = mix(h, (w.visible ? 1ull : 0ull) | (w.inaudible ? 2ull : 0ull));
    }
    h = mix(h, impacts.size());
    for (const CapturedImpactCue& ic : impacts) {
        h = mix_s(h, ic.event);
        h = mix_f(h, ic.position.x);
        h = mix_f(h, ic.position.y);
        h = mix(h, (ic.visible ? 1ull : 0ull) | (ic.inaudible ? 2ull : 0ull));
    }
    h = mix(h, tsw_cues.size());
    for (const TswCue& c : tsw_cues) {
        h = mix(h, static_cast<uint64_t>(c.object));
        h = mix(h, static_cast<uint64_t>(c.kind));
        h = mix(h, c.frame);
    }
    h = mix(h, presentation_events.size());
    for (const sim::PresentationEvent& pe : presentation_events) {
        h = mix(h, static_cast<uint64_t>(pe.kind));
        h = mix(h, static_cast<uint64_t>(pe.object));
        h = mix(h, static_cast<uint64_t>(pe.type));
    }
    return h;
}

BattleAudioTickBatch capture_battle_audio_tick(const sim::BattleReadView& rv, const objects::ObjectStore& store,
                                               const objects::GameObjectTypes& types,
                                               const BattleAudioCaptureInput& input) {
    BattleAudioTickBatch batch;
    batch.tick = input.tick ? input.tick : rv.frame();
    batch.local_player = input.local_player;
    batch.corruption_mission = input.corruption_mission;
    batch.advance_sim_tick = input.advance_sim_tick;

    if (input.presentation_events) batch.presentation_events = *input.presentation_events;

    const auto eval_mute = [&](objects::ObjectId id) -> GameAudioHost::ObjectMute {
        if (id == objects::kNoObjectId) return {};
        return GameAudioHost::object_mute(
            rv.is_stealthed(id, rv.frame()),
            input.script_hidden && input.script_hidden(id),
            rv.fog_object_hidden(input.local_player, id, false));
    };

    const auto pos_of = [&](objects::ObjectId id, const Vec3& fallback) -> Vec3 {
        if (id != objects::kNoObjectId) {
            const objects::ObjectHandle h = store.find(id);
            if (store.exists(h)) return store.position(h);
        }
        return fallback;
    };

    // 1. Live unit snapshot (positions, visibility, movement & self-destruct state evaluated AT THE TICK).
    std::unordered_map<uint64_t, GameAudioHost::ObjectMute> mute_map;
    for (const objects::ObjectId id : rv.movement_unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) continue;
        const GameAudioHost::ObjectMute m = eval_mute(id);
        mute_map.emplace(static_cast<uint64_t>(id), m);

        CapturedAudioObject obj;
        obj.id = id;
        obj.type = store.type(h);
        obj.owner = store.owner(h);
        obj.position = store.position(h);
        obj.visible = !m.hidden;
        obj.inaudible = m.inaudible;
        obj.hyperspace_departing = rv.hyperspace_departing(id);
        obj.moving = !obj.hyperspace_departing && rv.engine_moving(rv.movement_speed(id));
        if (obj.type != objects::kNone && obj.type < types.size() &&
            rv.ability_active(id, tactical::abilities::kSelfDestruct)) {
            const std::string_view sd = types.get_string(obj.type, "Selt_Destruct_SFXEvent_Start_Die");
            if (!sd.empty()) obj.self_destruct_event = std::string(sd);
        }
        batch.objects.push_back(std::move(obj));
    }

    // 2. Animation sounds (ID, name, position, and visibility evaluated AT THE TICK so teardown never loses them).
    batch.anim_sounds.reserve(input.anim_sounds.size());
    for (const GameAudioHost::AnimSound& a : input.anim_sounds) {
        if (a.event.empty()) continue;
        const auto oid = static_cast<objects::ObjectId>(a.object);
        const auto it = mute_map.find(a.object);
        const GameAudioHost::ObjectMute m = (it != mute_map.end()) ? it->second : eval_mute(oid);
        CapturedAnimSound cs;
        cs.object = a.object;
        cs.event = std::string(a.event);
        cs.position = pos_of(oid, a.position);
        cs.visible = !m.hidden;
        cs.inaudible = m.inaudible;
        batch.anim_sounds.push_back(std::move(cs));
    }

    // 3. Spin-away deaths (ID, type, position owned).
    batch.spin_deaths.reserve(input.spin_deaths.size());
    for (const GameAudioHost::SpinDeath& s : input.spin_deaths) {
        batch.spin_deaths.push_back({s.object, s.type, s.position});
    }

    // 4. Engine loop requests & restarts.
    if (const sim::BattleRecords* rec = rv.tick_records()) {
        for (const tactical::hangar::EngineLoopRequest& r : rec->engine_loop_requests()) {
            CapturedEngineLoopCue c;
            c.object = static_cast<uint64_t>(r.id);
            c.op = r.op;
            c.loop = r.loop;
            c.start = r.start;
            c.fade = r.fade;
            if (r.op == tactical::hangar::EngineLoopOp::DrawWeapon ||
                r.op == tactical::hangar::EngineLoopOp::HolsterWeapon) {
                const objects::ObjectHandle h = store.find(r.id);
                if (store.alive(h)) {
                    const std::string_view ev = types.get_string(
                        store.type(h),
                        r.op == tactical::hangar::EngineLoopOp::DrawWeapon ? "SFXEvent_Draw_Weapon"
                                                                           : "SFXEvent_Holster_Weapon");
                    c.weapon_event = std::string(ev);
                    c.position = store.position(h);
                }
            }
            batch.engine_loops.push_back(std::move(c));
        }
        for (const objects::ObjectId id : rec->engines_restarted()) {
            batch.engines_restarted.push_back(static_cast<uint64_t>(id));
        }
        batch.tsw_cues = tsw_cues(rec->special_weapon_events(), store);
    }

    // 5. Projectile hits (impact SFX, position & visibility at the tick).
    for (const tactical::combat::HitEvent& e : rv.hit_events()) {
        const auto target_id = static_cast<objects::ObjectId>(e.victim);
        const GameAudioHost::ObjectMute m = eval_mute(target_id);
        if (e.projectile_desc < rv.combat_data().projectiles.size()) {
            const objects::TypeIndex pt = types.resolve_name(rv.combat_data().projectiles[e.projectile_desc].name);
            if (pt != objects::kNone && pt < types.size()) {
                const std::string_view ev = types.get_string(pt, "Projectile_SFXEvent_Detonate");
                if (!ev.empty()) {
                    CapturedImpactCue ic;
                    ic.event = std::string(ev);
                    ic.position = Vec3{e.position.x, e.position.y, e.position.z};
                    ic.visible = !m.hidden;
                    ic.inaudible = m.inaudible;
                    batch.impacts.push_back(std::move(ic));
                }
            }
        }
        if (store.exists(store.find(target_id)) && store.owner(store.find(target_id)) == input.local_player) {
            batch.combat_involved = true;
        }
    }

    // 6. Combat involvement from deaths.
    for (const tactical::combat::DeathEvent& d : rv.deaths()) {
        const objects::ObjectHandle h = store.find(d.id);
        const objects::ObjectHandle kh = store.find(d.killer);
        if ((store.exists(h) && store.owner(h) == input.local_player) ||
            (store.exists(kh) && store.owner(kh) == input.local_player)) {
            batch.combat_involved = true;
        }
    }

    return batch;
}

OrderedBattleAudioStream::OrderedBattleAudioStream(size_t max_batches)
    : max_batches_(std::max<size_t>(max_batches, 1)) {}

uint64_t OrderedBattleAudioStream::publish(BattleAudioTickBatch batch) {
    std::lock_guard<std::mutex> lock(mutex_);
    batch.sequence = ++committed_seq_;
    while (batches_.size() >= max_batches_) {
        batches_.pop_front();
        ++dropped_batches_;
    }
    batches_.push_back(std::make_shared<const BattleAudioTickBatch>(std::move(batch)));
    return committed_seq_;
}

void OrderedBattleAudioStream::peek(uint64_t up_to_cursor,
                                    std::vector<std::shared_ptr<const BattleAudioTickBatch>>& out) const {
    out.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& b : batches_) {
        if (b->sequence > up_to_cursor) break;
        out.push_back(b);
    }
}

void OrderedBattleAudioStream::acknowledge(uint64_t up_to_cursor) {
    std::lock_guard<std::mutex> lock(mutex_);
    while (!batches_.empty() && batches_.front()->sequence <= up_to_cursor) batches_.pop_front();
}

void OrderedBattleAudioStream::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    batches_.clear();
    dropped_batches_ = 0;
}

uint64_t OrderedBattleAudioStream::committed_cursor() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return committed_seq_;
}

size_t OrderedBattleAudioStream::pending_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return batches_.size();
}

size_t OrderedBattleAudioStream::retained_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t n = 0;
    for (const auto& b : batches_)
        if (b) n += b->owned_bytes();
    return n;
}

uint64_t OrderedBattleAudioStream::dropped_batches() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_batches_;
}

void BattleAudioPlayer::play_batch(GameAudioHost& audio, const BattleAudioTickBatch& batch,
                                   const objects::GameObjectTypes& types,
                                   std::vector<AudioCueTraceEntry>* trace) {
    if (batch.advance_sim_tick) audio.sim_tick();
    audio.set_corruption_mission(batch.corruption_mission);

    // 1. Presentation events (in captured tick order).
    if (!batch.presentation_events.empty()) {
        audio.on_events(batch.presentation_events, types, batch.local_player);
        if (trace) {
            for (const sim::PresentationEvent& pe : batch.presentation_events) {
                AudioCueTraceEntry te;
                te.tick = batch.tick;
                te.kind = CapturedAudioCueKind::PresentationEvent;
                te.object = static_cast<uint64_t>(pe.object);
                te.position = Vec3{pe.x, pe.y, pe.z};
                te.visible = true;
                te.played = true;
                trace->push_back(std::move(te));
            }
        }
    }

    // 2. Apply captured-at-tick visibility/mute sets and object positions BEFORE playing any cue so late queries
    //    never leak a hidden source or suppress an earlier visible sound.
    std::vector<std::pair<uint64_t, Vec3>> positions;
    positions.reserve(batch.objects.size());
    std::vector<objects::ObjectId> live;
    live.reserve(batch.objects.size());
    std::vector<GameAudioHost::SelfDestructCue> sd_cues;
    for (const CapturedAudioObject& o : batch.objects) {
        live.push_back(o.id);
        positions.emplace_back(static_cast<uint64_t>(o.id), o.position);
        if (o.inaudible) audio.inaudible_.insert(static_cast<uint64_t>(o.id));
        else audio.inaudible_.erase(static_cast<uint64_t>(o.id));
        if (!o.visible) audio.hidden_.insert(static_cast<uint64_t>(o.id));
        else audio.hidden_.erase(static_cast<uint64_t>(o.id));

        if (audio.game_) {
            if (const auto sp = std::lower_bound(audio.spawned_.begin(), audio.spawned_.end(), o.id);
                sp == audio.spawned_.end() || *sp != o.id) {
                audio.spawned_.insert(sp, o.id);
                audio.game_->object_spawned(static_cast<uint64_t>(o.id), audio.sounds(types, o.type), o.position);
                ++audio.stats_.spawned;
            }
            if (!o.hyperspace_departing) {
                audio.game_->object_moving(static_cast<uint64_t>(o.id), o.moving);
            }
        }
        if (!o.self_destruct_event.empty()) {
            sd_cues.push_back({static_cast<uint64_t>(o.id), o.self_destruct_event, o.position});
        }
    }
    audio.set_object_positions(std::move(positions));
    if (!sd_cues.empty()) {
        audio.self_destruct_lines(sd_cues);
        if (trace) {
            for (const auto& sc : sd_cues) {
                trace->push_back({batch.tick, CapturedAudioCueKind::UnitSelfDestruct, sc.object,
                                  std::string(sc.event), sc.position, true, true});
            }
        }
    }

    // 3. Animation sounds: filter strictly by captured-at-tick visibility & position (survives source teardown!).
    if (!batch.anim_sounds.empty()) {
        std::vector<GameAudioHost::AnimSound> audible;
        audible.reserve(batch.anim_sounds.size());
        for (const CapturedAnimSound& a : batch.anim_sounds) {
            const bool allow = a.visible && !a.inaudible;
            if (allow) audible.push_back({a.object, a.event, a.position});
            if (trace) {
                trace->push_back({batch.tick, CapturedAudioCueKind::AnimSound, a.object, a.event, a.position,
                                  a.visible, allow});
            }
        }
        if (!audible.empty()) audio.animation_sounds(audible);
    }

    // 4. Spin-away deaths.
    if (!batch.spin_deaths.empty()) {
        std::vector<GameAudioHost::SpinDeath> spins;
        spins.reserve(batch.spin_deaths.size());
        for (const CapturedSpinDeath& s : batch.spin_deaths) {
            spins.push_back({s.object, s.type, s.position});
            if (trace) {
                trace->push_back({batch.tick, CapturedAudioCueKind::SpinAwayDeath, s.object, "", s.position, true, true});
            }
        }
        audio.spin_away_deaths(spins, types);
    }

    // 5. Engine loop requests & restarts.
    if (audio.game_) {
        for (const CapturedEngineLoopCue& r : batch.engine_loops) {
            using Op = tactical::hangar::EngineLoopOp;
            switch (r.op) {
                case Op::Loop:
                    if (r.loop == tactical::hangar::EngineLoop::Idle) audio.game_->set_engine_idle_loop(r.object, r.start);
                    else audio.game_->set_engine_moving_loop(r.object, r.start);
                    break;
                case Op::Suppress: audio.game_->suppress_engine_audio(r.object, r.fade); break;
                case Op::Unsuppress: audio.game_->clear_engine_audio_suppression(r.object); break;
                case Op::DrawWeapon:
                case Op::HolsterWeapon:
                    if (!r.weapon_event.empty()) audio.game_->object_sfx(r.object, r.weapon_event, r.position);
                    break;
            }
            ++audio.stats_.engine_loop_requests;
            if (trace) {
                trace->push_back({batch.tick, CapturedAudioCueKind::EngineLoop, r.object, r.weapon_event, r.position,
                                  true, true});
            }
        }
        for (const uint64_t id : batch.engines_restarted) {
            audio.game_->engines_online(id);
            ++audio.stats_.engine_restarts;
            if (trace) {
                trace->push_back({batch.tick, CapturedAudioCueKind::EngineRestart, id, "", {}, true, true});
            }
        }
    }

    // 6. Weapon fires & projectile impacts (using captured-at-tick visibility and coordinates).
    for (const CapturedWeaponFireCue& f : batch.weapon_fires) {
        const bool allow = f.visible && !f.inaudible;
        if (allow) audio.weapon_fired(f.shooter, f.hardpoint_fire, f.shooter_fire, f.position);
        if (trace) {
            trace->push_back({batch.tick, CapturedAudioCueKind::WeaponFire, f.shooter,
                              !f.hardpoint_fire.empty() ? f.hardpoint_fire : f.shooter_fire, f.position, f.visible,
                              allow});
        }
    }
    for (const CapturedImpactCue& ic : batch.impacts) {
        const bool allow = ic.visible && !ic.inaudible;
        if (allow && audio.game_) {
            if (audio.game_->impact(ic.event, ic.position) != 0) ++audio.stats_.hits;
        }
        if (trace) {
            trace->push_back({batch.tick, CapturedAudioCueKind::ProjectileImpact, 0, ic.event, ic.position, ic.visible,
                              allow});
        }
    }

    // 7. TSW cues & combat notifications.
    if (!batch.tsw_cues.empty()) {
        audio.tsw_audio(batch.tsw_cues, types);
        if (trace) {
            for (const TswCue& c : batch.tsw_cues) {
                trace->push_back({batch.tick, CapturedAudioCueKind::TswCue, static_cast<uint64_t>(c.object), "",
                                  Vec3{c.position.x, c.position.y, c.position.z}, true, true});
            }
        }
    }
    if (batch.combat_involved || batch.base_attacked) {
        audio.combat(batch.combat_involved, batch.base_attacked, batch.base_victim);
        if (trace) {
            trace->push_back({batch.tick, CapturedAudioCueKind::CombatNotify, 0,
                              batch.base_attacked ? "base_attacked" : "combat", batch.base_victim, true, true});
        }
    }

    // 8. Prune removed objects from spawned_ tracking.
    if (audio.game_ && !batch.objects.empty()) {
        std::sort(live.begin(), live.end());
        size_t keep = 0;
        for (const objects::ObjectId sid : audio.spawned_) {
            if (std::binary_search(live.begin(), live.end(), sid)) {
                audio.spawned_[keep++] = sid;
                continue;
            }
            audio.game_->object_removed(static_cast<uint64_t>(sid));
            ++audio.stats_.removed;
            audio.inaudible_.erase(static_cast<uint64_t>(sid));
            audio.hidden_.erase(static_cast<uint64_t>(sid));
        }
        audio.spawned_.resize(keep);
    }
}

void BattleAudioCursor::reset() {
    consumed_cursor_ = 0;
}

uint32_t BattleAudioCursor::play_up_to(OrderedBattleAudioStream& stream, uint64_t acquired_cursor,
                                       GameAudioHost& audio, const objects::GameObjectTypes& types,
                                       std::vector<AudioCueTraceEntry>* trace, bool acknowledge) {
    if (acquired_cursor <= consumed_cursor_) return 0;
    std::vector<std::shared_ptr<const BattleAudioTickBatch>> pending;
    stream.peek(acquired_cursor, pending);
    uint32_t played = 0;
    for (const auto& b : pending) {
        if (!b || b->sequence <= consumed_cursor_) continue;
        BattleAudioPlayer::play_batch(audio, *b, types, trace);
        ++played;
    }
    consumed_cursor_ = acquired_cursor;
    if (acknowledge) stream.acknowledge(acquired_cursor);
    return played;
}

uint32_t BattleAudioCursor::drain_without_draw(OrderedBattleAudioStream& stream, GameAudioHost& audio,
                                               const objects::GameObjectTypes& types,
                                               std::vector<AudioCueTraceEntry>* trace, bool acknowledge) {
    const uint64_t cur = stream.committed_cursor();
    if (cur <= consumed_cursor_) return 0;
    return play_up_to(stream, cur, audio, types, trace, acknowledge);
}

}  // namespace alamo::game