// #1912 (05a): Split battle audio post-tick capture from main-thread playback.
// Every tick's animation sound IDs/names/positions/visibility, spin-away deaths, presentation events, and battle cues
// are copied at the tick into an owned immutable BattleAudioTickBatch (BattleAudioCapture). Playback runs strictly on main via
// BattleAudioCursor in ascending sequence/tick order without ever touching live TacticalBattle or ObjectStore state.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/game/battle_fx.hpp"
#include "alamo/game/game_audio_host.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/presentation_events.hpp"

namespace alamo::game {

enum class CapturedAudioCueKind : uint8_t {
    AnimSound = 0,
    SpinAwayDeath = 1,
    Battle = 2,  // a BattleAudioCue; AudioCueTraceEntry::call says which
    UnitSelfDestruct = 3,
    TswCue = 4,
    CombatNotify = 5,
    PresentationEvent = 6,
};

// One sound call that BattleAudioCapture decided on, with everything playback needs.
struct BattleAudioCue {
    enum class Call : uint8_t {
        ObjectSfx,      // `event` attached to `object`
        StopObjectSfx,  // `event` on `object`
        PointSfx,       // `event` 3D at `position`
        WeaponFire,     // the same for a shot of `object` (Audio.xml Test_Disable_Weapon_Fire_SFX)
        Gui,            // `event` 2D by name; when it is refused, `if_refused`
        Faction,        // the local faction's line of the tag `event`, 2D
        StealthReveal,  // the stealth reveal's own event, 2D
        Speech,         // `event` queued
        ClashSpeech,    // all speech stops, then `event` is queued
        ResultMusic,    // the win (`on`) / lose music against the faction `event`
        Sighted,        // a unit of `type` came into view; `on` = an enemy's
        DeathEnd,       // the sounds of `object` stop, `event` plays at `position`
        EngineIdle,     // the idle loop on / off
        EngineMoving,   // the moving loop on / off
        EngineSuppress,  // engine audio off with the fade `seconds` (< 0: the event's own)
        EngineUnsuppress,
        EnginesOnline,
    };
    Call call = Call::ObjectSfx;
    bool on = false;
    bool fogged = false;  // hidden from the local player at the tick: start gate 9 refuses the sound
    uint64_t object = 0;
    objects::TypeIndex type = objects::kNone;
    std::string event, if_refused;
    Vec3 position{};
    float seconds = -1.0f;
    uint64_t GameAudioStats::*counted = nullptr;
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
    std::string self_destruct_event;
};

// Owned immutable per-tick battle audio snapshot. Zero pointers to TacticalBattle, ObjectStore, or SimAnimation.
struct BattleAudioTickBatch {
    uint64_t sequence = 0;  // monotonic sequence assigned on publish
    uint64_t tick = 0;
    int32_t local_player = 0;
    bool advance_sim_tick = true;
    bool super_weapon_present = false;
    bool combat_involved = false;
    bool base_attacked = false;
    Vec3 base_victim{};
    int32_t retreating_player = -1;
    std::string_view weather = "CLEAR";  // GameAudioHost::weather_name's literal
    float weather_intensity = 1.0f;
    bool weather_affects_local = true;

    std::vector<CapturedAudioObject> objects;
    std::vector<CapturedAnimSound> anim_sounds;
    std::vector<CapturedSpinDeath> spin_deaths;
    std::vector<BattleAudioCue> cues;  // play order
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
    BattleAudioCue::Call call = BattleAudioCue::Call::ObjectSfx;  // kind Battle only
    uint64_t object = 0;
    std::string event;
    Vec3 position{};
    bool visible = true;
    bool played = false;

    bool operator==(const AudioCueTraceEntry& o) const {
        return tick == o.tick && kind == o.kind && call == o.call && object == o.object && event == o.event &&
               position.x == o.position.x && position.y == o.position.y && position.z == o.position.z &&
               visible == o.visible && played == o.played;
    }
};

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
    static bool play_cue(GameAudioHost& audio, const BattleAudioCue& cue, const objects::GameObjectTypes& types);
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