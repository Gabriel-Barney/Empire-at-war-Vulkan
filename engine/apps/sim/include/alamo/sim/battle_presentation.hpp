#pragma once

#include <string>
#include <utility>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/movement/common.hpp"

namespace alamo::sim {

// #335 (map4 t04 / t05): the drawing state a map placement gives its object, read by render::apply_battle_state.
//   * tilt: the placement rotation's x / y (radians) on top of the store facing's yaw. Retail's object matrix 0x3ac530 is
//     Rz(+0x98) Ry(+0x94) Rx(+0x90) Rz(90 deg) [H]; the trailing Rz(90) is the model-side frame the port's yaw already
//     takes (object_transform of the yaw facing = Rz(yaw)), so the port draws Rz(yaw) Ry(tilt_y) Rx(tilt_x). +0x90 is
//     mini 05 (0x39ce40 copies +0x84 there), overwritten by mini 0x12 when the placement stores it. Only objects without
//     a LOCOMOTOR: retail hands the locomotor body yaw alone, so a mover's next matrix drops the tilt [M: when].
//   * alt: mini 0x2B, the value retail stores at obj +0x300 at load (0x39ce40 case 0x2b, a 4-byte int) [H]; -1 = no
//     mini. It is not drawn: +0x300 is the previous damage stage of 0x3ac290, which the map-load finish 0x3a0930 runs
//     on every object, and the drawn ALT (model +0xc4) comes from health [H] (docs/re/MAP_PLACEMENT_ROTATION_AND_ALT.md).
//     Kept as data, with spawn_health (the store health after the spawn), for the load-time Land_Damage_SFX follow-up.
struct MapPlacementPose {
    float tilt_x = 0.0f;  // radians
    float tilt_y = 0.0f;  // radians
    int32_t alt = -1;
    float spawn_health = 0.0f;
};

// A render-side attachment reported by the sim (Damaged_Smoke_Asset_Name at 75 % / 50 %).
struct AttachedEffect {
    objects::ObjectId id = objects::kNoObjectId;
    std::string asset;
    uint8_t percent = 75;
    uint32_t frame = 0;
};

namespace presentation {

// A station upgrade done (battle order): the host copies selection / control groups old -> new and plays the
// announcement (owner = the upgrade object's owner: own / ally / enemy SFXEvent_Starbase_*_Upgraded).
struct StationUpgrade {
    objects::ObjectId old_station = objects::kNoObjectId, new_station = objects::kNoObjectId;
    int32_t owner = -1;
};

struct BombingRunCamera {
    objects::ObjectId bomber = objects::kNoObjectId, marker = objects::kNoObjectId;
    Vec3 bomber_at{}, marker_at{};
    float speed = 0.0f, range = 0.0f;
};

struct UnitHudStatus {
    bool bribed = false;         // obj +0x3cc: converted by a Tactical_Bribe (AbilitySystem::bribed)
    int32_t bombs = 0;           // obj +0x328 over the team: live projectiles stuck to it with Friendly_Damage_Amount > 0
    bool garrison_flag = false;  // obj +0x3a2 & 2 (spawned), or [port] a skirmish start-force unit (SkGarrison ids)
    int32_t garrison_slots = 0;  // Num_Garrison_Slots of a garrison holder
    int32_t garrison_used = 0;   // slots taken: the occupants' summed Garrison_Value (capacity - free)
    // #296 lt_weather_icon (gate 0x2f9950 [H], docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "lt_weather_icon"): the current
    // weather's accuracy modifier for the unit's weapon (its Projectile_Types entry at the weapon index, category
    // ROCKET / MPTL_ROCKET / LASER; a TURRET object also ROCKET's) and its sight modifier (Weather_Category). 1.0
    // without weather (or below the 0.5 blend), for a Weatherproof owner and for other categories. The host compares
    // them with GameConstants Min_Accuracy_For_Icon / Min_Sight_Range_For_Icon.
    float weather_accuracy = 1.0f;
    float weather_sight = 1.0f;
    // #296 surface_mod_icon (CombatSystem::surface_icon_step): the surface under the unit (0: none / space / no
    // SURFACE_FX instance) and what entering it does to the icon string - `surface_icon_keep`: the previous one stays,
    // else `surface_icon` ("" = cleared). The host applies it when the surface changes (retail keeps the string per
    // object; the port's sim does not, so the host holds it).
    uint32_t surface = 0;
    bool surface_icon_keep = true;
    std::string surface_icon;
};

struct SidebarFeed {
    std::vector<objects::TypeIndex> completed;
    std::vector<std::pair<objects::TypeIndex, float>> building;
    std::string weather_icon;
    bool interdicted = false;
};

struct Reserve {
    objects::ObjectId galactic_id = objects::kNoObjectId;  // Reinforce event "unit"
    uint32_t type = 0;
    float population = 0.0f;
    uint32_t units = 0;  // tactical objects it spawns
};

struct IconLink {
    objects::ObjectId unit = objects::kNoObjectId, squad = objects::kNoObjectId;
};

struct QueuedOrder {
    enum class Kind : uint8_t { Move, Attack, MoveToObject, Ability };
    Kind kind = Kind::Move;
    uint8_t player = 0;
    uint32_t group = 0;                             // issuing command serial
    objects::ObjectId target = objects::kNoObjectId; // Attack / MoveToObject / Ability 40 target
    int32_t hardpoint = -1;                          // Attack: hard point index (-1 any)
    float x = 0.0f, y = 0.0f;                        // Move: destination (clamped); Ability 57: ground point
    float facing = tactical::movement::kNoFacing;    // Move
    bool attack_move = false;                        // Move / MoveToObject: attack orders kept
    uint8_t flags = 0;                               // Move: the event's movement flags (MoveOrder::flags)
    commands::EventData ability{};                   // Ability: the command (users / units replaced at start)
};

struct BuildOptionInfo {
    int32_t type = -1;
    int32_t cost = 0;
    uint32_t queued = 0;
    uint8_t block = 0;
};

}  // namespace presentation
}  // namespace alamo::sim
