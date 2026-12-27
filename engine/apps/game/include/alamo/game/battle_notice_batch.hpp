// #1913 (05b): Ordered battle notice stream across missed frames, repeated frames, saturation bursts, and minimized windows.
// Captures bombardment flashes, reserve growth, victory banners, radar pings, superweapon camera cues, and tactical intro
// cues at the tick into owned immutable batches. Banners, flashes, movies, and camera triggers stay strictly on main.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "alamo/game/battle_fx.hpp"
#include "alamo/game/battle_observers.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_records.hpp"

namespace alamo::game {

enum class BattleNoticeKind : uint8_t {
    BombardFlash = 0,
    ReserveGrew = 1,
    Victory = 2,
    RadarPing = 3,
    SuperweaponCamera = 4,
    IntroCue = 5,
};

struct BattleNotice {
    uint64_t sequence = 0;  // monotonic sequence assigned on stream publish
    uint64_t tick = 0;
    BattleNoticeKind kind = BattleNoticeKind::BombardFlash;

    // Owned payloads (zero pointers to simulation state):
    Vec3 position{};
    Vec3 color{};
    float intensity = 0.0f;
    float seconds = 0.0f;
    int32_t player = -1;
    bool won = false;
    bool corruption_mission = false;
    TswCue tsw_cue{};
    std::string speech_event;
    std::string advisor_movie;

    bool is_critical() const {
        return kind == BattleNoticeKind::Victory || kind == BattleNoticeKind::IntroCue;
    }

    bool operator==(const BattleNotice& o) const {
        return tick == o.tick && kind == o.kind &&
               position.x == o.position.x && position.y == o.position.y && position.z == o.position.z &&
               color.x == o.color.x && color.y == o.color.y && color.z == o.color.z &&
               intensity == o.intensity && seconds == o.seconds && player == o.player &&
               won == o.won && corruption_mission == o.corruption_mission &&
               tsw_cue.object == o.tsw_cue.object && tsw_cue.kind == o.tsw_cue.kind && tsw_cue.frame == o.tsw_cue.frame &&
               speech_event == o.speech_event && advisor_movie == o.advisor_movie;
    }
};

struct BattleNoticeTickBatch {
    uint64_t sequence = 0;
    uint64_t tick = 0;
    std::vector<BattleNotice> notices;

    size_t owned_bytes() const;
    uint32_t cue_count() const { return static_cast<uint32_t>(notices.size()); }
    uint64_t deterministic_digest() const;
};

inline constexpr float kBaseAttackPingSeconds = 4.0f;  // #479 0x2de700(HUD, pos, 4.0)

struct BattleNoticeCaptureInput {
    uint64_t tick = 0;
    int32_t local_player = 0;
    bool corruption_mission = false;
    std::function<float(objects::TypeIndex)> shot_z_adjust;
    std::span<const Vec3> base_attack_pings;
    std::string intro_speech;
    std::string intro_advisor_movie;
};

// Captures one tick's battle notices (bombardment, reserve, victory, radar, superweapon camera, intro) on the owner.
BattleNoticeTickBatch capture_battle_notices_tick(const sim::BattleReadView& rv, const objects::ObjectStore& store,
                                                  BattleObservers& observers, const BattleNoticeCaptureInput& input);

enum class NoticePublishStatus : uint8_t {
    Ok = 0,
    SaturatedCoalesced = 1,  // bounded queue was full; oldest non-critical batch evicted while preserving critical notices
    SaturatedRejected = 2,   // reject_when_full == true and queue is at capacity
};

// Bounded thread-safe stream of ordered per-tick battle notice batches.
class OrderedBattleNoticeStream {
public:
    explicit OrderedBattleNoticeStream(size_t max_batches = 64, bool reject_when_full = false);

    NoticePublishStatus publish(BattleNoticeTickBatch batch, uint64_t* out_cursor = nullptr);
    void peek(uint64_t up_to_cursor, std::vector<std::shared_ptr<const BattleNoticeTickBatch>>& out) const;
    void acknowledge(uint64_t up_to_cursor);
    void clear();

    uint64_t committed_cursor() const;
    size_t pending_count() const;
    size_t retained_bytes() const;
    uint64_t saturation_count() const;
    size_t capacity() const { return max_batches_; }

private:
    size_t max_batches_ = 64;
    bool reject_when_full_ = false;
    mutable std::mutex mutex_;
    std::deque<std::shared_ptr<const BattleNoticeTickBatch>> batches_;
    uint64_t committed_seq_ = 0;
    uint64_t saturation_count_ = 0;
};

// Main-thread consumer cursor delivering notices strictly in ascending sequence/tick order without duplicate replay.
class BattleNoticeCursor {
public:
    using Sink = std::function<void(const BattleNotice&)>;

    void reset();

    // Delivers all notices in batches with sequence in (consumed_cursor_, acquired_cursor] in ascending order.
    // Repeated frames with the same acquired_cursor deliver zero notices.
    uint32_t consume(OrderedBattleNoticeStream& stream, uint64_t acquired_cursor, const Sink& sink,
                     bool acknowledge = true);

    // Pumps and acknowledges pending notices while minimized so the bounded queue never stalls and resuming draws
    // cannot replay already-pumped notices.
    uint32_t pump_while_minimized(OrderedBattleNoticeStream& stream, const Sink& sink, bool acknowledge = true);

    uint64_t consumed_cursor() const { return consumed_cursor_; }

private:
    uint64_t consumed_cursor_ = 0;
};

}  // namespace alamo::game