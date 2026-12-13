#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/abilities/space_fields.hpp"
#include "alamo/tactical/abilities/special_weapons.hpp"
#include "alamo/tactical/movement/hyperspace.hpp"

namespace alamo::sim {

class TacticalMode;

struct BattleL1 {
    struct L1Constants {
        float asteroid_field_damage = 20.0f, asteroid_field_damage_rate = 0.20f;
        float max_bombing_run_interval = 120.0f, min_bombing_run_interval = 120.0f;
        int32_t bombing_run_reduction_per_squadron = 0;
        float max_bombard_interval = 260.0f, min_bombard_interval = 260.0f;
        // the skirmish "special weapons" option (0x140b154bc & 4, HUD_GAPS §9.2) gates skirmish bombing runs. [port] no
        // lobby: GameConstants MP_Default_Allow_SuperWeapons (shipped yes).
        bool skirmish_superweapons = true;
        // cu8l t03 (CU8K_T03_T08_T09_RE §1.9): GameConstants In_Game_Cinematics (GC 0x140b16dd2; shipped True), one of the
        // three gates of the start fleet's hyperspace arrival.
        bool in_game_cinematics = true;
        Vec3 bombardment_offset{0.0f, 0.0f, 600.0f};
        std::vector<int32_t> bombardment_distribution{0, 3, 1, 2, 3, 2, 0, 1, 2, 1, 3, 0, 1, 2, 0, 3, 0, 2, 1, 3, 3, 2, 1, 0};
    };
    struct L1Faction {
        std::vector<std::string> bombard_ships;        // Bombardment_Required_Orbital_Ships
        std::vector<std::string> bombard_projectiles;  // Bombardment_Projectile (one per salvo; the last repeats)
        std::vector<std::string> bombard_particles;    // Bombardment_Particle (one per salvo; the last repeats)
        int32_t salvos = 0, shots_per_salvo = 0;       // Bombardment_Number_Of_Salvos / _Shots_Per_Salvo
        float shot_delay = 0.0f, salvo_delay = 0.0f, initial_delay = 0.0f;  // seconds
        bool playable = false;                         // Is_Playable (+0x20a8)
        std::string skirmish_land_bomber;              // Skirmish_Land_Bomber (the skirmish bombing-run bomber type)
        // #314 Bombardment_Lighting_Color_List (3 numbers per entry) / _Intensity_List / _Seconds_List, by salvo index
        std::vector<Vec3> light_colors;
        std::vector<float> light_intensities, light_seconds;
    };
    struct L1Tracker {
        objects::ObjectId id = objects::kNoObjectId;
        float acc = 0.0f, rate = 0.0f;
        uint32_t next = 0;
    };
    struct L1Bombard {
        int32_t player = -1;
        uint32_t faction = 0xFFFFFFFFu;
        bool enabled = false, available = false, in_progress = false, timer_only = true, disabled = false;
        uint32_t ready = 0, interval = 0, start = 0, next_shot = 0, cursor = 0;
        int64_t deferred = -1;
        int32_t shot = 0, salvo = 0;
        Vec3 target;
    };
    struct L1Bomber {
        objects::ObjectId id = objects::kNoObjectId, marker = objects::kNoObjectId;
        Vec3 pos, dir, exit;
        float speed = 0.0f;
        uint32_t next_fire = 0;
        int32_t projectile = -1;
        float range = 0.0f, recharge = 0.0f;
    };
    struct L1BombingRun {
        int32_t player = -1;
        bool enabled = false, available = false, in_progress = false, disabled = false;
        uint32_t ready = 0, interval = 0, last_start = 0;
        int32_t bomber_type = -1;
        std::vector<L1Bomber> bombers;
        uint32_t total = 0;
    };
    // Saved dummy transforms for state 10 of TSW_PLANET_DESTROY.
    struct L1TswDebris {
        objects::ObjectId tsw = objects::kNoObjectId;
        int32_t type = -1;  // the dead dummy's type (Death_By_TSW_Replacements)
        Vec3 pos{}, facing{};
    };

    tactical::abilities::SpecialWeaponSystem weapons;
    std::vector<std::pair<int32_t, uint32_t>> desc_cache;  // (type, desc index), lookup only
    tactical::movement::HyperspaceDepartures jumps;
    tactical::movement::EngineControl engines;
    tactical::abilities::SpaceFieldIndex fields;
    L1Constants constants;
    std::vector<objects::ObjectId> in_asteroid;  // ASTEROID_FIELD_DAMAGE stamps set (ascending id)
    std::vector<L1Tracker> trackers;                                // DAMAGE_TRACKING, ascending id
    std::vector<std::pair<objects::ObjectId, int32_t>> final_blow;  // ascending id
    std::vector<L1Faction> factions;
    std::vector<L1Bombard> bombard;
    std::vector<L1BombingRun> runs;
    std::vector<std::pair<int32_t, int32_t>> extra_projectiles;  // (type, CombatData projectile) appended for strikes
    std::vector<int32_t> retreat_increments;
    std::vector<float> flight_increments;
    TacticalMode* mode = nullptr;
    bool used = false;               // some pack / jump / engine entry existed (CRC section on from then)
    bool planet_destroyed = false;
    int32_t tsw_story_winner = -1;
    std::vector<L1TswDebris> tsw_debris;

    TacticalMode* battle_mode() const { return mode; }
    void note_weather_start() { used = true; }
    bool has_activity() const { return used; }
    bool departing(objects::ObjectId id) const { return jumps.departing(id); }
    bool cinematics_enabled() const { return constants.in_game_cinematics; }
    const L1Bombard* enabled_bombardment(int32_t player) const {
        for (const L1Bombard& r : bombard)
            if (r.player == player) return r.enabled ? &r : nullptr;
        return nullptr;
    }
    bool has_bombing_run(int32_t player) const {
        return std::any_of(runs.begin(), runs.end(), [player](const L1BombingRun& r) { return r.player == player && r.enabled; });
    }

    const tactical::abilities::SpecialWeaponSystem& special_weapons() const { return weapons; }
    void add_duplicate(objects::ObjectId id) { (void)weapons.add_duplicate(id); }
    void change_owner(objects::ObjectId id, int32_t owner) { weapons.set_owner(id, owner); }
    uint32_t victory_holds() const { return weapons.victory_holds(); }
    void set_story_winner(int32_t player) { tsw_story_winner = player; }

    void disable_engines(objects::ObjectId id, float seconds, uint32_t frame) {
        engines.disable(id, seconds, frame);
        used = true;
    }

    void repair_engines(objects::ObjectId id, uint32_t frame) {
        if (engines.repair_online(id, frame)) used = true;
    }
};

}  // namespace alamo::sim
