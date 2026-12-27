#pragma once

// Shared declarations for TacticalBattle member definitions. The combat hooks and map helpers
// are separate so a change to either only rebuilds the topics that use them.
#include "alamo/sim/tactical_battle.hpp"

namespace alamo::sim {

namespace tc = alamo::tactical::combat;
namespace ta = alamo::tactical::abilities;
namespace mv = alamo::tactical::movement;
namespace cmd = alamo::commands;

namespace bo3split {
Vec3 facing_of_yaw(float yaw_deg);  // (cos, sin, 0)
float yaw_of(Vec3 f);
}  // namespace bo3split

}  // namespace alamo::sim
