#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "alamo/sim/battle_presentation.hpp"
#include "alamo/tactical/combat/rocket.hpp"
#include "alamo/tactical/movement/turret.hpp"

namespace alamo::sim {

class SimAnimation;

struct BattleVisuals {
    struct TimedObject {  // PARTICLE objects (death frame) and dummy targets (spawn frame)
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        uint32_t frame = 0;
    };

    struct HitParticle {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        objects::ObjectId host = objects::kNoObjectId;
        Vec3 offset{}, facing{}, normal_local{}, normal{};
    };

    struct SpinWreck {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        Vec3 v{};
        std::vector<Vec3> pts;
        float dist = 0.0f, acc = 0.0f, roll = 0.0f, pitch = 0.0f, yaw = 0.0f;
        uint32_t born = 0;                      // battle frame of the death: the first service is on a later tick
        tactical::combat::RocketSpline spline;  // not saved: rebuilt from pts (build_spin_spline)
    };

    struct StructureTurret {
        objects::ObjectId id = objects::kNoObjectId;
        bool on = false;
        tactical::movement::TurretState s;
        float speed = 0.0f, extent = 180.0f, rest_delay = 2.0f;
        float rest[3] = {0.0f, 0.0f, 0.0f};
    };

    using BackgroundStart = std::function<std::function<void()>(std::function<void()>)>;

    bool emit_presentation = false;
    std::vector<TimedObject> particles;  // spawn order; frame = death frame
    std::vector<HitParticle> hit_particles;
    std::vector<TimedObject> dummies;    // spawn order; frame = spawn frame
    // death clone objects (kFlagDeathClone) in spawn order; frame = battle frame of the removal from the
    // death plan (kForeverFrame: kept until the battle ends). The battle owns their removal (headless and with anim).
    std::vector<TimedObject> death_clones;
    SimAnimation* clone_models = nullptr;
    BackgroundStart background;  // #109 (set_background)
    // #357 (tactical_battle_spin.cpp): spin-away wrecks in spawn order, each also in death_clones (kForeverFrame until its
    // service ends it); the movable units' position snapshots; the motion a dying unit's clone inherits.
    std::vector<SpinWreck> spin_wrecks;
    std::vector<StructureTurret> structure_turrets;
    std::vector<AttachedEffect> effects;
};

}  // namespace alamo::sim
