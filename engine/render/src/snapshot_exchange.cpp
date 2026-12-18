#include <cassert>
#include <cstring>
// #1905 (03): coherent, immutable battle snapshot publication and exchange.
#include "alamo/render/snapshot_exchange.hpp"

#include <algorithm>

namespace alamo::render {

namespace {
template <class T>
size_t vec_bytes(const std::vector<T>& v) {
    return v.size() * sizeof(T);
}

size_t fog_bytes(const FogFrameInput* fog) {
    if (!fog) return 0;
    return sizeof(FogFrameInput) + vec_bytes(fog->state) + vec_bytes(fog->fade) + vec_bytes(fog->reinforce);
}
}  // namespace

std::span<const std::string> PublishedAppearance::hidden_sub_objects(objects::ObjectId id) const {
    const auto it = hidden_meshes.find(id);
    return it != hidden_meshes.end() ? std::span<const std::string>(it->second) : std::span<const std::string>();
}

std::string_view PublishedAppearance::hidden_proxy(objects::ObjectId id) const {
    const auto it = hidden_proxies.find(id);
    return it != hidden_proxies.end() ? std::string_view(it->second) : std::string_view{};
}

PublishedEmitterOverride PublishedAppearance::emitter_override(objects::ObjectId id) const {
    const auto it = emitter_overrides.find(id);
    return it != emitter_overrides.end() ? it->second : PublishedEmitterOverride{};
}

size_t appearance_bytes(const PublishedAppearance& a) {
    size_t n = sizeof(PublishedAppearance) + a.weather.emitter.size() + a.anim_pose_bytes;
    for (const auto& [id, names] : a.hidden_meshes) {
        (void)id;
        n += sizeof(objects::ObjectId) + sizeof(std::vector<std::string>);
        for (const std::string& s : names) n += sizeof(std::string) + s.size();
    }
    for (const auto& [id, proxy] : a.hidden_proxies) {
        (void)id;
        n += sizeof(objects::ObjectId) + sizeof(std::string) + proxy.size();
    }
    n += a.emitter_overrides.size() * (sizeof(objects::ObjectId) + sizeof(PublishedEmitterOverride));
    return n;
}

size_t snapshot_bytes(const SimSnapshot& s) {
    size_t n = sizeof(SimSnapshot);
    n += vec_bytes(s.objects);
    n += vec_bytes(s.hardpoint_destroyed);
    n += vec_bytes(s.hardpoint_turret);
    n += vec_bytes(s.effects);
    for (const SnapshotEffect& e : s.effects) n += e.asset.size() + e.bone.size();
    n += vec_bytes(s.hardpoint_events);
    n += vec_bytes(s.muzzles);
    for (const SnapshotMuzzle& m : s.muzzles) n += m.bone.size();
    n += vec_bytes(s.foot_plants);
    for (const SnapshotFootPlant& fp : s.foot_plants) n += fp.trigger.size();
    n += vec_bytes(s.ability_events);
    n += vec_bytes(s.projectiles);
    n += vec_bytes(s.beams);
    for (const SnapshotBeam& b : s.beams) n += b.style.texture.size();
    n += vec_bytes(s.jamming.jammers) + vec_bytes(s.jamming.jammed) + vec_bytes(s.jamming.stealthed) +
         vec_bytes(s.jamming.heal_blobs);
    for (const SnapshotJammer& j : s.jamming.jammers) n += j.blob_material.size();
    for (const SnapshotJammer& j : s.jamming.heal_blobs) n += j.blob_material.size();
    n += vec_bytes(s.world_effects);
    for (const SimWorldEffect& w : s.world_effects) n += w.asset.size();
    n += fog_bytes(s.fog.get());
    return n;
}

float snapshot_alpha(const SnapshotTiming& timing, uint64_t now_ns) {
    if (timing.discontinuity || timing.paused) return 1.0f;
    if (timing.prior_completed_ns == 0 || timing.completed_ns <= timing.prior_completed_ns) return 1.0f;
    if (now_ns <= timing.completed_ns) return 0.0f;
    const uint64_t pace_ns = static_cast<uint64_t>(std::max<uint32_t>(timing.period_ms, 1u)) * 1'000'000ull;
    const uint64_t raw_dt = timing.completed_ns - timing.prior_completed_ns;
    const uint64_t period_ns = std::clamp(raw_dt, pace_ns, 2ull * pace_ns);
    const uint64_t elapsed = now_ns - timing.completed_ns;
    if (elapsed >= period_ns) return 1.0f;
    return static_cast<float>(static_cast<double>(elapsed) / static_cast<double>(period_ns));
}

uint64_t SnapshotExchange::compute_integrity_digest(const PublishedSnapshot& pub) {
    auto mix = [](uint64_t h, uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
        return h;
    };
    uint64_t h = 14695981039346656037ull;
    h = mix(h, pub.timing.generation);
    h = mix(h, pub.timing.mode_instance);
    h = mix(h, pub.timing.tick);
    h = mix(h, pub.timing.completed_ns);
    h = mix(h, pub.event_cursor);
    h = mix(h, static_cast<uint64_t>(pub.copy_bytes));
    if (pub.snapshot) {
        h = mix(h, pub.snapshot->objects.size());
        h = mix(h, pub.snapshot->effects.size());
        h = mix(h, pub.snapshot->beams.size());
        h = mix(h, pub.snapshot->projectiles.size());
        for (const SnapshotObject& o : pub.snapshot->objects) {
            h = mix(h, static_cast<uint64_t>(o.id));
            uint32_t px = 0, py = 0, pz = 0;
            std::memcpy(&px, &o.position.x, sizeof(px));
            std::memcpy(&py, &o.position.y, sizeof(py));
            std::memcpy(&pz, &o.position.z, sizeof(pz));
            h = mix(h, (static_cast<uint64_t>(px) << 32) | py);
            h = mix(h, pz);
        }
    }
    return h;
}

bool SnapshotExchange::verify_retained_pair(const Pair& pair) {
    if (!pair.curr) return !pair.prev;
    if (pair.curr->integrity_digest != 0 && compute_integrity_digest(*pair.curr) != pair.curr->integrity_digest) {
        return false;
    }
    if (pair.event_cursor != pair.curr->event_cursor) return false;
    if (pair.prev) {
        if (pair.prev->integrity_digest != 0 && compute_integrity_digest(*pair.prev) != pair.prev->integrity_digest) {
            return false;
        }
        if (pair.curr->timing.discontinuity) return false;
        if (pair.prev->timing.generation != pair.curr->timing.generation ||
            pair.prev->timing.mode_instance != pair.curr->timing.mode_instance) {
            return false;
        }
    }
    return true;
}

void SnapshotExchange::bind_producer_owner(std::thread::id tid) {
    std::lock_guard<std::mutex> lock(owner_mutex_);
    has_producer_owner_ = true;
    producer_owner_ = tid;
}

void SnapshotExchange::clear_producer_owner() {
    std::lock_guard<std::mutex> lock(owner_mutex_);
    has_producer_owner_ = false;
    producer_owner_ = {};
}

void SnapshotExchange::bind_consumer_owner(std::thread::id tid) {
    std::lock_guard<std::mutex> lock(owner_mutex_);
    has_consumer_owner_ = true;
    consumer_owner_ = tid;
}

void SnapshotExchange::clear_consumer_owner() {
    std::lock_guard<std::mutex> lock(owner_mutex_);
    has_consumer_owner_ = false;
    consumer_owner_ = {};
}

uint64_t SnapshotExchange::foreign_access_count() const {
    return foreign_accesses_.load(std::memory_order_acquire);
}

uint64_t SnapshotExchange::publish(PublishedSnapshot pub, std::vector<SnapshotEvent> events) {
    {
        std::lock_guard<std::mutex> olock(owner_mutex_);
        if (has_producer_owner_ && producer_owner_ != std::this_thread::get_id()) {
            foreign_accesses_.fetch_add(1, std::memory_order_relaxed);
            assert(false && "SnapshotExchange::publish called from non-owner thread");
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    // Commit the event batch BEFORE exposing its cursor on the published snapshot.
    for (SnapshotEvent& ev : events) {
        ev.sequence = ++committed_seq_;
        events_.push_back(std::move(ev));
    }
    pub.event_cursor = committed_seq_;
    pub.integrity_digest = compute_integrity_digest(pub);
    auto next = std::make_shared<const PublishedSnapshot>(std::move(pub));
    const bool reset_history =
        next->timing.discontinuity || !pair_.curr ||
        pair_.curr->timing.generation != next->timing.generation ||
        pair_.curr->timing.mode_instance != next->timing.mode_instance;
    pair_.prev = reset_history ? nullptr : pair_.curr;
    pair_.curr = std::move(next);
    pair_.event_cursor = committed_seq_;
    ++pair_.published;
    return committed_seq_;
}

SnapshotExchange::Pair SnapshotExchange::acquire() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pair_;
}

void SnapshotExchange::peek_events(uint64_t up_to_cursor, std::vector<SnapshotEvent>& out) const {
    out.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    for (const SnapshotEvent& ev : events_) {
        if (ev.sequence > up_to_cursor) break;
        out.push_back(ev);
    }
}

void SnapshotExchange::acknowledge_events(uint64_t up_to_cursor) {
    {
        std::lock_guard<std::mutex> olock(owner_mutex_);
        if (has_consumer_owner_ && consumer_owner_ != std::this_thread::get_id()) {
            foreign_accesses_.fetch_add(1, std::memory_order_relaxed);
            assert(false && "SnapshotExchange::acknowledge_events called from non-owner thread");
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    while (!events_.empty() && events_.front().sequence <= up_to_cursor) events_.pop_front();
}

void SnapshotExchange::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    pair_ = {};
    events_.clear();
}

uint64_t SnapshotExchange::committed_cursor() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return committed_seq_;
}

uint64_t SnapshotExchange::published() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pair_.published;
}

size_t SnapshotExchange::retained_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t n = 0;
    if (pair_.prev) n += pair_.prev->copy_bytes;
    if (pair_.curr && pair_.curr != pair_.prev) n += pair_.curr->copy_bytes;
    for (const SnapshotEvent& ev : events_) n += sizeof(SnapshotEvent) + ev.payload.size() + ev.data_bytes;
    return n;
}

size_t SnapshotExchange::pending_event_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_.size();
}

}  // namespace alamo::render