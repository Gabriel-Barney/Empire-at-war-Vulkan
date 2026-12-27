#include "alamo/game/battle_audio_batch.hpp"

#include <algorithm>
#include <cstring>

#include "alamo/audio/audio_system.hpp"
#include "alamo/audio/game_audio.hpp"

namespace alamo::game {

size_t BattleAudioTickBatch::owned_bytes() const {
    size_t n = sizeof(BattleAudioTickBatch);
    n += objects.size() * sizeof(CapturedAudioObject);
    for (const auto& o : objects) n += o.self_destruct_event.size();
    n += anim_sounds.size() * sizeof(CapturedAnimSound);
    for (const auto& a : anim_sounds) n += a.event.size();
    n += spin_deaths.size() * sizeof(CapturedSpinDeath);
    n += cues.size() * sizeof(BattleAudioCue);
    for (const auto& c : cues) n += c.event.size() + c.if_refused.size();
    n += tsw_cues.size() * sizeof(TswCue);
    return n;
}

uint32_t BattleAudioTickBatch::cue_count() const {
    return static_cast<uint32_t>(anim_sounds.size() + spin_deaths.size() + cues.size() + tsw_cues.size() + presentation_events.size() +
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
    h = mix(h, cues.size());
    for (const BattleAudioCue& c : cues) {
        h = mix(h, static_cast<uint64_t>(c.call));
        h = mix(h, (c.on ? 1ull : 0ull) | (c.fogged ? 2ull : 0ull));
        h = mix(h, c.object);
        h = mix(h, c.type);
        h = mix_s(h, c.event);
        h = mix_s(h, c.if_refused);
        h = mix_f(h, c.position.x);
        h = mix_f(h, c.position.y);
        h = mix_f(h, c.seconds);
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

// Plays one cue. Whether a sound started; a call without a sound of its own (a stop, an engine loop) counts as started.
bool BattleAudioPlayer::play_cue(GameAudioHost& audio, const BattleAudioCue& c, const objects::GameObjectTypes& types) {
    using Call = BattleAudioCue::Call;
    if (!audio.game_) return false;
    audio::GameAudio& game = *audio.game_;
    bool started = true;
    switch (c.call) {
        case Call::ObjectSfx: started = game.object_sfx(c.object, c.event, c.position) != 0; break;
        case Call::StopObjectSfx: game.stop_object_sfx(c.object, c.event); break;
        case Call::PointSfx: started = game.impact(c.event, c.position, 0, c.fogged) != 0; break;
        case Call::WeaponFire: started = game.weapon_fire(0, c.event, c.position, c.fogged) != 0; break;
        case Call::Gui: started = game.gui_sfx(c.event) != 0 || (!c.if_refused.empty() && game.gui_sfx(c.if_refused) != 0); break;
        case Call::Faction: audio.faction_sfx(c.event); break;
        case Call::StealthReveal: started = audio.stealth_reveal() != 0; break;
        case Call::ClashSpeech:
            audio.system_->stop_all_speech();
            audio.speech(c.event);
            break;
        case Call::Speech: audio.speech(c.event); break;
        case Call::ResultMusic: audio.battle_end(c.on, c.event); break;
        case Call::Sighted: started = audio.unit_sighted(types, c.type, c.on); break;
        case Call::DeathEnd:
            game.object_dead(c.object);
            started = game.impact(c.event, c.position, 0, c.fogged) != 0;
            break;
        case Call::EngineIdle: game.set_engine_idle_loop(c.object, c.on); break;
        case Call::EngineMoving: game.set_engine_moving_loop(c.object, c.on); break;
        case Call::EngineSuppress: game.suppress_engine_audio(c.object, c.seconds); break;
        case Call::EngineUnsuppress: game.clear_engine_audio_suppression(c.object); break;
        case Call::EnginesOnline: game.engines_online(c.object); break;
    }
    if (started && c.counted) ++(audio.stats_.*c.counted);
    return started;
}

void BattleAudioPlayer::play_batch(GameAudioHost& audio, const BattleAudioTickBatch& batch,
                                   const objects::GameObjectTypes& types,
                                   std::vector<AudioCueTraceEntry>* trace) {
    if (batch.advance_sim_tick) audio.sim_tick();
    audio.retreating_player_ = batch.retreating_player;

    const auto trace_cue = [&](CapturedAudioCueKind kind, uint64_t object, std::string_view event, const Vec3& position,
                               bool visible = true, bool played = true) {
        AudioCueTraceEntry& e = trace->emplace_back();
        e.tick = batch.tick;
        e.kind = kind;
        e.object = object;
        e.event = std::string(event);
        e.position = position;
        e.visible = visible;
        e.played = played;
    };

    // 1. Presentation events (in captured tick order).
    if (!batch.presentation_events.empty()) {
        audio.on_events(batch.presentation_events, types, batch.local_player);
        if (trace) {
            for (const sim::PresentationEvent& pe : batch.presentation_events)
                trace_cue(CapturedAudioCueKind::PresentationEvent, static_cast<uint64_t>(pe.object), {}, Vec3{pe.x, pe.y, pe.z});
        }
    }

    // 2. Apply captured-at-tick visibility/mute sets BEFORE playing any cue so late queries never leak a hidden source or
    //    suppress an earlier visible sound. New units start their ambient and engine loops; the ones that left the battle
    //    (retreat / hyperspace out finished, silent removal, death) lose every attached instance at once.
    std::vector<objects::ObjectId> live;
    live.reserve(batch.objects.size());
    std::vector<GameAudioHost::SelfDestructCue> sd_cues;
    for (const CapturedAudioObject& o : batch.objects) {
        live.push_back(o.id);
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
    std::sort(live.begin(), live.end());
    std::erase_if(audio.spawned_, [&](objects::ObjectId id) {
        if (std::binary_search(live.begin(), live.end(), id)) return false;
        if (audio.game_) audio.game_->object_removed(static_cast<uint64_t>(id));
        ++audio.stats_.removed;
        audio.inaudible_.erase(static_cast<uint64_t>(id));
        audio.hidden_.erase(static_cast<uint64_t>(id));
        return true;
    });
    audio.super_weapon_report(batch.super_weapon_present);
    audio.weather(batch.weather, batch.weather_intensity, batch.weather_affects_local);
    audio.self_destruct_lines(sd_cues);  // an empty list stops the lines of the last tick's units
    if (trace) {
        for (const auto& sc : sd_cues) trace_cue(CapturedAudioCueKind::UnitSelfDestruct, sc.object, sc.event, sc.position);
    }

    // 3. Animation sounds: filter strictly by captured-at-tick visibility & position (survives source teardown!).
    if (!batch.anim_sounds.empty()) {
        std::vector<GameAudioHost::AnimSound> audible;
        audible.reserve(batch.anim_sounds.size());
        for (const CapturedAnimSound& a : batch.anim_sounds) {
            const bool allow = a.visible && !a.inaudible;
            if (allow) audible.push_back({a.object, a.event, a.position});
            if (trace) {
                trace_cue(CapturedAudioCueKind::AnimSound, a.object, a.event, a.position, a.visible, allow);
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
                trace_cue(CapturedAudioCueKind::SpinAwayDeath, s.object, {}, s.position);
            }
        }
        audio.spin_away_deaths(spins, types);
    }

    // 5. The battle's cues, in capture order.
    for (const BattleAudioCue& c : batch.cues) {
        play_cue(audio, c, types);
        if (trace) {
            trace_cue(CapturedAudioCueKind::Battle, c.object, c.event, c.position, !c.fogged, !c.fogged);
            trace->back().call = c.call;
        }
    }

    // 6. TSW cues & combat notifications.
    if (!batch.tsw_cues.empty()) {
        audio.tsw_audio(batch.tsw_cues, types);
        if (trace) {
            for (const TswCue& c : batch.tsw_cues) {
                trace_cue(CapturedAudioCueKind::TswCue, static_cast<uint64_t>(c.object), {}, Vec3{c.position.x, c.position.y, c.position.z});
            }
        }
    }
    if (batch.combat_involved || batch.base_attacked) {
        audio.combat(batch.combat_involved, batch.base_attacked, batch.base_victim);
        if (trace) {
            trace_cue(CapturedAudioCueKind::CombatNotify, 0, batch.base_attacked ? "base_attacked" : "combat", batch.base_victim);
        }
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