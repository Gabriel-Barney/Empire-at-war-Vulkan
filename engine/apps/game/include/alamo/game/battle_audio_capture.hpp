// The one rule that turns a battle tick into sounds (#2212, #2213). BattleAudioCapture reads the battle after each tick,
// on the thread that owns it, and returns what to play as an owned BattleAudioTickBatch; BattleAudioPlayer plays the batch
// on main. Inline play and the dedicated simulation thread both go through here, so neither can miss a sound the other
// has. The capture keeps what it compares ticks with (seen shots, shield states, running loops, announced lines).
#pragma once
#include <array>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "alamo/audio/game_audio.hpp"
#include "alamo/game/battle_audio_batch.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"

namespace alamo::audio {
struct FactionAudio;
}

namespace alamo::game {

struct BattleAudioCaptureInput {
    int32_t local_player = 0;
    bool corruption_mission = false;  // a tactical corruption mission (0x28ae30): its own HUD result lines
    bool advance_sim_tick = true;
    std::function<bool(objects::ObjectId)> script_hidden;  // Lua Hide(true) mutes the object
    std::span<const GameAudioHost::AnimSound> anim_sounds;
    std::span<const GameAudioHost::SpinDeath> spin_deaths;
    const sim::PresentationEvents* presentation_events = nullptr;
};

class BattleAudioCapture {
public:
    // A new battle: forgets the last one. `player_factions[p]` = player p's Faction name ("" / out of range: no faction
    // sounds for its objects). `rules` must outlive the battle.
    void begin(const BattleAudioRules& rules, std::vector<std::string> player_factions);

    // One battle tick. A second call on the same frame (a capture while paused) returns the objects without any sound.
    BattleAudioTickBatch tick(const sim::BattleReadView& rv, const objects::ObjectStore& store, const objects::GameObjectTypes& types,
                              const BattleAudioCaptureInput& input);

    const audio::FactionAudio* faction(int32_t player) const;  // null: no such player or no Factions.xml entry

private:
    struct Tick {
        const sim::BattleReadView& rv;
        const objects::ObjectStore& store;
        const objects::GameObjectTypes& types;
        const BattleAudioCaptureInput& in;
        int32_t local_player;
        BattleAudioTickBatch& out;

        objects::TypeIndex type_of(objects::ObjectId id) const {
            const objects::ObjectHandle h = store.find(id);
            return store.exists(h) ? store.type(h) : objects::kNone;
        }
        int32_t owner_of(objects::ObjectId id) const {
            const objects::ObjectHandle h = store.find(id);
            return store.exists(h) ? store.owner(h) : -1;
        }
        Vec3 position_of(objects::ObjectId id, const Vec3& gone = {}) const {
            const objects::ObjectHandle h = store.find(id);
            return store.exists(h) ? store.position(h) : gone;
        }
        GameAudioHost::ObjectMute mute(objects::ObjectId id) const;

        // The sound calls, in the order they are played. `counted` counts the sounds that started (faction lines and speech:
        // every call). An empty event is no call, except in cue().
        using Counter = uint64_t GameAudioStats::*;
        BattleAudioCue& cue(BattleAudioCue::Call call, objects::ObjectId object, std::string_view event = {}, const Vec3& position = {},
                            Counter counted = nullptr) const;
        void object_sfx(objects::ObjectId object, std::string_view event, const Vec3& position, Counter counted = nullptr) const;
        void stop_sfx(objects::ObjectId object, std::string_view event) const;
        void point_sfx(std::string_view event, const Vec3& position, Counter counted, bool fogged = false) const;
        void gui(std::string_view event, Counter counted, std::string_view if_refused = {}) const;
        void faction(std::string_view faction_tag, Counter counted) const;
        void speech(std::string_view event, Counter counted) const;
    };

    // battle_audio_capture.cpp: the units and their sounds
    void units(const Tick& tick);
    void animation(const Tick& tick);
    void engine_loops(const Tick& tick);
    void death_clone_ends(const Tick& tick);
    void turret_loops(const Tick& tick);
    void ability_loops(const Tick& tick);
    void weapon_fire(const Tick& tick);
    void projectile_hits(const Tick& tick);
    void abilities(const Tick& tick);
    void hyperspace(const Tick& tick);
    void shields(const Tick& tick);
    void base_attacked(const Tick& tick);
    // battle_audio_lines.cpp: announcements and the other events of the tick
    void unit_lines(const Tick& tick);
    void strike_lines(const Tick& tick);
    void ability_lines(const Tick& tick);
    void build_pads(const Tick& tick);
    void clash_speech(const Tick& tick);
    void damage_lines(const Tick& tick);
    void result_lines(const Tick& tick);
    void control_lines(const Tick& tick);
    void base_shields(const Tick& tick);
    void retreat_lines(const Tick& tick);
    void hardpoint_losses(const Tick& tick);

    // MCX4_PRES_RE_ANSWERS_2 Q3: the abilities that run their record's SFXEvent_Special_Ability_Loop while active (types 30,
    // 31, 50, 52, 55, 58).
    static constexpr std::array<uint8_t, 6> kLoopAbilities{tactical::abilities::kTractorBeam, tactical::abilities::kEnergyWeapon,
                                                           tactical::abilities::kRadioactiveContaminate, tactical::abilities::kForceSight,
                                                           tactical::abilities::kSuperLaser, tactical::abilities::kLeechShields};
    // A type's sounds the capture asks for every tick; most types have few, so a unit without one costs one lookup.
    struct TypeSounds {
        audio::UnitSounds unit;
        std::string shields_down, shields_up, turret_loop, self_destruct;
        std::array<std::string, kLoopAbilities.size()> ability_loops;
        bool has_ability_loop = false;
    };
    const TypeSounds& sounds(const objects::GameObjectTypes& types, objects::TypeIndex t);

    BattleAudioRules rules_;
    std::vector<std::string> player_factions_;
    std::unordered_map<objects::TypeIndex, TypeSounds> sounds_;  // lookup only
    std::map<std::pair<objects::TypeIndex, uint8_t>, GameAudioHost::AbilitySfx> ability_sfx_;
    std::vector<objects::TypeIndex> super_weapon_types_;  // every faction's Faction_Super_Weapon
    bool super_weapon_types_ready_ = false;

    // What this battle has done so far.
    struct Seen {
        uint32_t frame = UINT32_MAX;  // the last tick
        uint32_t shot_serial = 0;
        bool shots = false;          // shot_serial is set
        DelayedFireSounds delayed_shots;
        size_t hyperspace = 0;       // BattleRecords::hyperspace_sfx() entries voiced
        uint32_t activation = 0;     // the last AbilityActivation::serial voiced
        std::map<objects::ObjectId, bool> shield_up;
        struct DeathClone {
            objects::TypeIndex type = objects::kNone;
            Vec3 position{};
        };
        std::map<objects::ObjectId, DeathClone> death_clones;  // living, last seen
        std::set<objects::ObjectId> death_clones_ended;        // voiced, still in the store until the flush
        struct TurretTurn {
            float yaw = 0.0f, elevation = 0.0f;
            bool playing = false;
        };
        std::unordered_map<objects::ObjectId, TurretTurn> turrets;  // lookup only
        struct AbilityLoop {
            std::string event;
            objects::ObjectId target = objects::kNoObjectId;  // the target the loop also runs on
        };
        std::map<std::pair<objects::ObjectId, uint8_t>, AbilityLoop> ability_loops;
        struct TswApproach {
            float eta = 0.0f;
            uint8_t said = 0;  // bit 0..3: 60 / 30 / 15 / 5 s announced
            bool arming = false, in_range = false;
        };
        std::map<objects::ObjectId, TswApproach> tsw_approach;
        std::map<objects::ObjectId, std::string> pad_loops;  // UC object -> its building loop event
        size_t station_upgrades = 0, clash_ends = 0, clash_lines = 0;
        int32_t control_point_timer = -1;
        bool victory = false;
        int32_t retreater = -1;
        std::map<objects::ObjectId, bool> base_shield_on;  // generator -> its last reported state
        std::map<objects::ObjectId, float> point_progress;
        bool unit_room = true;  // [M: starts true]
        std::vector<uint8_t> strikes_available;  // per player bit 0 bombard, bit 1 bombing run
        std::unordered_set<objects::ObjectId> sighted;  // units seen by the local player (lookup only)
        std::map<objects::ObjectId, int32_t> land_damage_stage;
    };
    Seen seen_;
};

}  // namespace alamo::game
