#include "alamo/game/battle_notice_batch.hpp"

#include <algorithm>
#include <cstring>

namespace alamo::game {

size_t BattleNoticeTickBatch::owned_bytes() const {
    size_t n = sizeof(BattleNoticeTickBatch) + notices.size() * sizeof(BattleNotice);
    for (const BattleNotice& x : notices) n += x.speech_event.size() + x.advisor_movie.size();
    return n;
}

uint64_t BattleNoticeTickBatch::deterministic_digest() const {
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
    h = mix(h, notices.size());
    for (const BattleNotice& x : notices) {
        h = mix(h, static_cast<uint64_t>(x.kind));
        h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(x.player)));
        h = mix(h, (x.won ? 1ull : 0ull) | (x.corruption_mission ? 2ull : 0ull));
        h = mix_f(h, x.position.x);
        h = mix_f(h, x.position.y);
        h = mix(h, static_cast<uint64_t>(x.tsw_cue.object));
        h = mix(h, static_cast<uint64_t>(x.tsw_cue.kind));
        h = mix(h, x.tsw_cue.frame);
        for (const auto& at : {x.tsw_cue.target_position, x.tsw_cue.station_position})
            for (const float f : {at ? at->x : 0.0f, at ? at->y : 0.0f, at ? at->z : 0.0f}) h = mix_f(h, f);
        h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(x.amount)));
        h = mix_s(h, x.speech_event);
        h = mix_s(h, x.advisor_movie);
    }
    return h;
}

BattleNoticeTickBatch capture_battle_notices_tick(const sim::BattleReadView& rv, const objects::ObjectStore& store,
                                                  BattleObservers& observers, const BattleNoticeCaptureInput& input) {
    BattleNoticeTickBatch batch;
    batch.tick = input.tick ? input.tick : rv.frame();
    if (!observers.new_frame(rv)) return batch;  // the dedicated thread captures while paused too

    // 1. Reserve growth notice.
    if (observers.reserves_grew(rv, input.local_player)) {
        BattleNotice n;
        n.tick = batch.tick;
        n.kind = BattleNoticeKind::ReserveGrew;
        n.player = input.local_player;
        batch.notices.push_back(std::move(n));
    }

    // 2. Victory / defeat banner notice.
    if (const auto won = observers.victory(rv, input.local_player)) {
        BattleNotice n;
        n.tick = batch.tick;
        n.kind = BattleNoticeKind::Victory;
        n.player = input.local_player;
        n.won = *won;
        n.corruption_mission = input.corruption_mission;
        batch.notices.push_back(std::move(n));
    }

    // 3. Bombardment flash notices.
    if (const sim::BattleRecords* rec = rv.tick_records()) {
        for (const sim::BattleRecords::BombardFlashEvent& bf : rec->bombard_flashes()) {
            BattleNotice n;
            n.tick = batch.tick;
            n.kind = BattleNoticeKind::BombardFlash;
            n.position = Vec3{bf.at.x, bf.at.y, bf.at.z};
            n.color = Vec3{bf.color.x, bf.color.y, bf.color.z};
            n.intensity = bf.intensity;
            n.seconds = bf.seconds;
            batch.notices.push_back(std::move(n));
        }
    }

    // 4. The local player's bounties, and the superweapon camera cues.
    const sim::BattleRecords* records = rv.tick_records();
    if (records)
        for (const auto& e : records->bounties_paid()) {
            if (e.player != input.local_player) continue;
            BattleNotice n;
            n.tick = batch.tick;
            n.kind = BattleNoticeKind::Bounty;
            n.player = e.player;
            n.amount = e.amount;
            n.position = e.at;
            if (e.type >= 0) n.position.z += input.shot_z_adjust(static_cast<objects::TypeIndex>(e.type));
            batch.notices.push_back(std::move(n));
        }
    for (const TswCue& c : records ? tsw_cues(records->special_weapon_events(), store) : std::vector<TswCue>{}) {
        BattleNotice n;
        n.tick = batch.tick;
        n.kind = BattleNoticeKind::SuperweaponCamera;
        n.tsw_cue = c;
        n.position = Vec3{c.position.x, c.position.y, c.position.z};
        batch.notices.push_back(std::move(n));
    }

    // 5. Base-attack radar ping notices.
    for (const Vec3& p : input.base_attack_pings) {
        BattleNotice n;
        n.tick = batch.tick;
        n.kind = BattleNoticeKind::RadarPing;
        n.position = p;
        n.seconds = kBaseAttackPingSeconds;
        batch.notices.push_back(std::move(n));
    }

    // 6. Tactical intro speech + advisor movie cue.
    if (const auto intro = input.galaxy ? observers.intro(rv, *input.galaxy, input.faction, input.local_player) : BattleObservers::Intro{};
        !intro.speech.empty()) {
        BattleNotice n;
        n.tick = batch.tick;
        n.kind = BattleNoticeKind::IntroCue;
        n.player = input.local_player;
        n.speech_event = intro.speech;
        n.advisor_movie = intro.movie;
        batch.notices.push_back(std::move(n));
    }

    return batch;
}

OrderedBattleNoticeStream::OrderedBattleNoticeStream(size_t max_batches, bool reject_when_full)
    : max_batches_(std::max<size_t>(max_batches, 1)), reject_when_full_(reject_when_full) {}

NoticePublishStatus OrderedBattleNoticeStream::publish(BattleNoticeTickBatch batch, uint64_t* out_cursor) {
    std::lock_guard<std::mutex> lock(mutex_);
    NoticePublishStatus status = NoticePublishStatus::Ok;
    if (batches_.size() >= max_batches_) {
        ++saturation_count_;
        if (reject_when_full_) {
            if (out_cursor) *out_cursor = committed_seq_;
            return NoticePublishStatus::SaturatedRejected;
        }
        // Evict the oldest batch that contains no critical (Victory / Intro) notice; fall back to front if all critical.
        auto victim = batches_.begin();
        for (auto it = batches_.begin(); it != batches_.end(); ++it) {
            const bool has_crit = std::any_of((*it)->notices.begin(), (*it)->notices.end(),
                                              [](const BattleNotice& n) { return n.is_critical(); });
            if (!has_crit) {
                victim = it;
                break;
            }
        }
        batches_.erase(victim);
        status = NoticePublishStatus::SaturatedCoalesced;
    }

    const uint64_t seq = ++committed_seq_;
    batch.sequence = seq;
    for (BattleNotice& n : batch.notices) n.sequence = seq;
    batches_.push_back(std::make_shared<const BattleNoticeTickBatch>(std::move(batch)));
    if (out_cursor) *out_cursor = seq;
    return status;
}

void OrderedBattleNoticeStream::peek(uint64_t up_to_cursor,
                                     std::vector<std::shared_ptr<const BattleNoticeTickBatch>>& out) const {
    out.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& b : batches_) {
        if (b->sequence > up_to_cursor) break;
        out.push_back(b);
    }
}

void OrderedBattleNoticeStream::acknowledge(uint64_t up_to_cursor) {
    std::lock_guard<std::mutex> lock(mutex_);
    while (!batches_.empty() && batches_.front()->sequence <= up_to_cursor) batches_.pop_front();
}

void OrderedBattleNoticeStream::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    batches_.clear();
}

uint64_t OrderedBattleNoticeStream::committed_cursor() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return committed_seq_;
}

size_t OrderedBattleNoticeStream::pending_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return batches_.size();
}

size_t OrderedBattleNoticeStream::retained_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t n = 0;
    for (const auto& b : batches_)
        if (b) n += b->owned_bytes();
    return n;
}

uint64_t OrderedBattleNoticeStream::saturation_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return saturation_count_;
}

void BattleNoticeCursor::reset() {
    consumed_cursor_ = 0;
}

uint32_t BattleNoticeCursor::consume(OrderedBattleNoticeStream& stream, uint64_t acquired_cursor, const Sink& sink,
                                     bool acknowledge) {
    if (acquired_cursor <= consumed_cursor_) return 0;
    std::vector<std::shared_ptr<const BattleNoticeTickBatch>> pending;
    stream.peek(acquired_cursor, pending);
    uint32_t delivered = 0;
    for (const auto& b : pending) {
        if (!b || b->sequence <= consumed_cursor_) continue;
        for (const BattleNotice& n : b->notices) {
            if (sink) sink(n);
            ++delivered;
        }
    }
    consumed_cursor_ = acquired_cursor;
    if (acknowledge) stream.acknowledge(acquired_cursor);
    return delivered;
}

}  // namespace alamo::game