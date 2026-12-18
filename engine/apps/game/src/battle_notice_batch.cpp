#include "alamo/game/battle_notice_batch.hpp"

#include <algorithm>

namespace alamo::game {

size_t BattleNoticeTickBatch::owned_bytes() const {
    size_t n = sizeof(BattleNoticeTickBatch) + notices.size() * sizeof(BattleNotice);
    for (const BattleNotice& x : notices) n += x.speech_event.size() + x.advisor_movie.size();
    return n;
}

BattleNoticeTickBatch capture_battle_notices_tick(const sim::BattleReadView& rv, const objects::ObjectStore& store,
                                                  BattleObservers& observers, const BattleNoticeCaptureInput& input) {
    BattleNoticeTickBatch batch;
    batch.tick = input.tick ? input.tick : rv.frame();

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

    // 4. Superweapon camera cues (from tick_events).
    const auto cues = observers.tick_events(rv, store, input.local_player, input.shot_z_adjust);
    for (const TswCue& c : cues) {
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
        n.seconds = 4.0f;
        batch.notices.push_back(std::move(n));
    }

    // 6. Tactical intro speech + advisor movie cue.
    if (!input.intro_speech.empty() || !input.intro_advisor_movie.empty()) {
        BattleNotice n;
        n.tick = batch.tick;
        n.kind = BattleNoticeKind::IntroCue;
        n.player = input.local_player;
        n.speech_event = input.intro_speech;
        n.advisor_movie = input.intro_advisor_movie;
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

uint32_t BattleNoticeCursor::pump_while_minimized(OrderedBattleNoticeStream& stream, const Sink& sink,
                                                  bool acknowledge) {
    const uint64_t cur = stream.committed_cursor();
    if (cur <= consumed_cursor_) return 0;
    return consume(stream, cur, sink, acknowledge);
}

}  // namespace alamo::game