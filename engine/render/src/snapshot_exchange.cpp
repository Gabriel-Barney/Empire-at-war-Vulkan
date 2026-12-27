// #1905 (03): coherent, immutable battle snapshot publication and exchange.
#include "alamo/render/snapshot_exchange.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <type_traits>

namespace alamo::render {

namespace {
// Payload beyond the record itself. A non-trivial element type must account for its own allocations.
size_t payload(const SnapshotEffect& e) { return e.asset.size() + e.bone.size(); }
size_t payload(const SnapshotMuzzle& m) { return m.bone.size(); }
size_t payload(const SnapshotFootPlant& p) { return p.trigger.size(); }
size_t payload(const SnapshotJammer& j) { return j.blob_material.size(); }
size_t payload(const SimWorldEffect& w) { return w.asset.size(); }
size_t payload(const SnapshotBeam& b) {
    const BeamStyle& s = b.style;
    size_t n = s.texture.size() + s.lightning.size() + s.start_bone.size() + s.end_bone.size();
    for (const auto& bone : s.bones) n += sizeof(std::string) + bone.size();
    return n;
}

template <class T>
size_t payload(const std::vector<T>& v) {
    size_t n = v.size() * sizeof(T);
    if constexpr (!std::is_trivially_copyable_v<T>)
        for (const T& item : v) n += payload(item);
    return n;
}

size_t payload(const SnapshotJamming& j) {
    return payload(j.jammers) + payload(j.jammed) + payload(j.stealthed) + payload(j.heal_blobs);
}
size_t payload(const std::shared_ptr<const FogFrameInput>& f) {
    return f ? sizeof(FogFrameInput) + payload(f->state) + payload(f->fade) + payload(f->reinforce) : 0;
}

void mix(uint64_t& h, uint64_t value) {
    h ^= value;
    h *= 1099511628211ull;
}

template <class T>
void sample_size(uint64_t& h, const std::vector<T>& v) {
    mix(h, v.size());
}
void sample_size(uint64_t& h, const SnapshotJamming& j) {
    mix(h, j.jammers.size());
    mix(h, j.jammed.size());
    mix(h, j.stealthed.size());
    mix(h, j.heal_blobs.size());
}
void sample_size(uint64_t& h, const std::shared_ptr<const FogFrameInput>& f) {
    mix(h, f ? f->state.size() : 0);
    mix(h, f ? f->fade.size() : 0);
    mix(h, f ? f->reinforce.size() : 0);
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
    SimSnapshot::visit_collections(s, [&](const auto& field) { n += payload(field); });
    return n;
}

uint64_t snapshot_sample(const SimSnapshot& s) {
    uint64_t h = 14695981039346656037ull;
    mix(h, s.tick);
    SimSnapshot::visit_collections(s, [&](const auto& field) { sample_size(h, field); });
    for (const SnapshotObject& o : s.objects) {
        mix(h, static_cast<uint64_t>(o.id));
        mix(h, o.type);
        mix(h, static_cast<uint64_t>(o.owner));
        mix(h, static_cast<uint64_t>(o.flags) | (o.script_hidden ? 0x100ull : 0ull));
        mix(h, std::bit_cast<uint32_t>(o.position.x));
        mix(h, std::bit_cast<uint32_t>(o.position.y));
        mix(h, std::bit_cast<uint32_t>(o.position.z));
        mix(h, std::bit_cast<uint32_t>(o.health_fraction));
    }
    return h;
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

namespace {
uint64_t publication_content(const PublishedSnapshot& pub) {
    uint64_t h = 14695981039346656037ull;
    mix(h, pub.timing.generation);
    mix(h, pub.timing.mode_instance);
    mix(h, pub.timing.tick);
    mix(h, pub.timing.completed_ns);
    mix(h, static_cast<uint64_t>(pub.copy_bytes));
    if (pub.snapshot) mix(h, snapshot_sample(*pub.snapshot));
    return h;
}
}  // namespace

uint64_t SnapshotExchange::compute_integrity_digest(const PublishedSnapshot& pub) {
    uint64_t h = publication_content(pub);
    mix(h, pub.event_cursor);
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
    // The snapshot is immutable. Only its event cursor needs to be stamped under the lock.
    pub.integrity_digest = publication_content(pub);
    std::lock_guard<std::mutex> lock(mutex_);
    // Commit the event batch BEFORE exposing its cursor on the published snapshot.
    for (SnapshotEvent& ev : events) {
        ev.sequence = ++committed_seq_;
        events_.push_back(std::move(ev));
    }
    pub.event_cursor = committed_seq_;
    mix(pub.integrity_digest, pub.event_cursor);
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