// #1912 (05a): Split battle audio post-tick capture from main-thread playback.
// Every tick's animation sound IDs/names/positions/visibility, spin-away deaths, presentation events, and battle cues
// are copied at the tick into an owned immutable BattleAudioTickBatch. Playback runs strictly on main via
// BattleAudioCursor in ascending sequence/tick order without ever touching live TacticalBattle or ObjectStore state.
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
#include "alamo/game/game_audio_host.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/presentation_events.hpp"
#include "alamo/tactical/hangar/engine_loops.hpp"

namespace alamo::game {

enum class CapturedAudioCueKind : uint8_t {
    AnimSound = 0,
    SpinAwayDeath = 1,
    WeaponFire = 2,
    ProjectileImpact = 3,
    EngineLoop = 4,
    EngineRestart = 5,
    UnitSelfDestruct = 6,
    TswCue = 7,
    CombatNotify = 8,
    PresentationEvent = 9,
};

struct CapturedAnimSound {
    uint64_t object = 0;
    std::string event;
    Vec3 position{};
    bool visible = true;    // evaluated at the tick (!fog_hidden && !script_hidden)
    bool inaudible = false; // evaluated at the tick (stealthed || script_hidden || fog_hidden)
};

struct CapturedSpinDeath {
    uint64_t object = 0;
    objects::TypeIndex type = objects::kNone;
    Vec3 position{};
};

struct CapturedAudioObject {
    objects::ObjectId id = objects::kNoObjectId;
    objects::TypeIndex type = objects::kNone;
    int32_t owner = -1;
    Vec3 position{};
    bool visible = true;
    bool inaudible = false;
    bool hyperspace_departing = false;
    bool moving = false;
    bool super_weapon = false;
    std::string self_destruct_event;
};

struct CapturedEngineLoopCue {
    uint64_t object = 0;
    tactical::hangar::EngineLoopOp op = tactical::hangar::EngineLoopOp::Loop;
    tactical::hangar::EngineLoop loop = tactical::hangar::EngineLoop::Idle;
    bool start = false;
    float fade = -1.0f;
    std::string weapon_event;
    Vec3 position{};
};

struct CapturedWeaponFireCue {
    uint64_t shooter = 0;
    std::string hardpoint_fire;
    std::string shooter_fire;
    Vec3 position{};
    bool visible = true;
    bool inaudible = false;
};

struct CapturedImpactCue {
    std::string event;
    Vec3 position{};
    bool visible = true;
    bool inaudible = false;
};

// Owned immutable per-tick battle audio snapshot. Zero pointers to TacticalBattle, ObjectStore, or SimAnimation.
struct BattleAudioTickBatch {
    uint64_t sequence = 0;  // monotonic sequence assigned on publish
    uint64_t tick = 0;
    int32_t local_player = 0;
    bool corruption_mission = false;
    bool advance_sim_tick = true;
    bool super_weapon_present = false;
    bool combat_involved = false;
    bool base_attacked = false;
    Vec3 base_victim{};

    std::vector<CapturedAudioObject> objects;
    std::vector<CapturedAnimSound> anim_sounds;
    std::vector<CapturedSpinDeath> spin_deaths;
    std::vector<CapturedEngineLoopCue> engine_loops;
    std::vector<uint64_t> engines_restarted;
    std::vector<CapturedWeaponFireCue> weapon_fires;
    std::vector<CapturedImpactCue> impacts;
    std::vector<TswCue> tsw_cues;
    sim::PresentationEvents presentation_events;

    size_t owned_bytes() const;
    uint32_t cue_count() const;
    uint64_t deterministic_digest() const;
};

// Tick-tagged playback trace record for comparing skipped/repeated/minimized consumption against inline playback.
struct AudioCueTraceEntry {
    uint64_t tick = 0;
    CapturedAudioCueKind kind = CapturedAudioCueKind::AnimSound;
    uint64_t object = 0;
    std::string event;
    Vec3 position{};
    bool visible = true;
    bool played = false;

    bool operator==(const AudioCueTraceEntry& o) const {
        return tick == o.tick && kind == o.kind && object == o.object && event == o.event &&
               position.x == o.position.x && position.y == o.position.y && position.z == o.position.z &&
               visible == o.visible && played == o.played;
    }
};

struct BattleAudioCaptureInput {
    uint64_t tick = 0;
    int32_t local_player = 0;
    bool corruption_mission = false;
    bool advance_sim_tick = true;
    std::function<bool(objects::ObjectId)> script_hidden;
    std::span<const GameAudioHost::AnimSound> anim_sounds;
    std::span<const GameAudioHost::SpinDeath> spin_deaths;
    const sim::PresentationEvents* presentation_events = nullptr;
};

// Captures one tick's audio state (positions, visibility, animation sounds, spin-away deaths, and battle cues) on
// the simulation owner while live state is valid. The returned batch owns every string and coordinate.
BattleAudioTickBatch capture_battle_audio_tick(const sim::BattleReadView& rv, const objects::ObjectStore& store,
                                               const objects::GameObjectTypes& types,
                                               const BattleAudioCaptureInput& input);

// Thread-safe ordered stream of immutable per-tick audio batches.
class OrderedBattleAudioStream {
public:
    explicit OrderedBattleAudioStream(size_t max_batches = 256);

    uint64_t publish(BattleAudioTickBatch batch);
    void peek(uint64_t up_to_cursor, std::vector<std::shared_ptr<const BattleAudioTickBatch>>& out) const;
    void acknowledge(uint64_t up_to_cursor);
    void clear();

    uint64_t committed_cursor() const;
    size_t pending_count() const;
    size_t retained_bytes() const;
    uint64_t dropped_batches() const;

private:
    size_t max_batches_ = 256;
    mutable std::mutex mutex_;
    std::deque<std::shared_ptr<const BattleAudioTickBatch>> batches_;
    uint64_t committed_seq_ = 0;
    uint64_t dropped_batches_ = 0;
};

// Main-thread playback helper & cursor: plays each batch exactly once in ascending tick order using captured-at-tick
// visibility and positions, keeping listener, mixing, and local voice selection on main.
struct BattleAudioPlayer {
    static void play_batch(GameAudioHost& audio, const BattleAudioTickBatch& batch,
                           const objects::GameObjectTypes& types,
                           std::vector<AudioCueTraceEntry>* trace = nullptr);
};

class BattleAudioCursor {
public:
    void reset();

    // Plays all batches with sequence in (consumed_cursor_, acquired_cursor] in ascending tick order.
    uint32_t play_up_to(OrderedBattleAudioStream& stream, uint64_t acquired_cursor, GameAudioHost& audio,
                        const objects::GameObjectTypes& types, std::vector<AudioCueTraceEntry>* trace = nullptr,
                        bool acknowledge = true);

    // Drains and plays pending batches even when no draw occurs (e.g. minimized window), advancing consumed_cursor_
    // so resume never replays already-consumed cues.
    uint32_t drain_without_draw(OrderedBattleAudioStream& stream, GameAudioHost& audio,
                                const objects::GameObjectTypes& types,
                                std::vector<AudioCueTraceEntry>* trace = nullptr, bool acknowledge = true);

    uint64_t consumed_cursor() const { return consumed_cursor_; }

private:
    uint64_t consumed_cursor_ = 0;
};

}  // namespace alamo::game