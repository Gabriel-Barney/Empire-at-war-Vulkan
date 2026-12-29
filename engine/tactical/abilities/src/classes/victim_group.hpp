// The victims of Force_Lightning and Drain_Life: the target and enemies around it.
#pragma once
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

struct VictimGroup {
    int32_t max = 0;      // Lightning_Max_Targets / Max_Drain_Victims / Max_Targets
    float radius = 0.0f;  // Lightning_Targets_Radius / Drain_Radius
};

// 0x6fcd60: the primary, then per enemy player (list order) that player's objects within the radius of the primary
// (ascending id) that the class accepts, up to the maximum.
void collect_victims(const ClassCall& c, const VictimGroup& g, ObjectId primary, std::vector<ObjectId>& out);

}  // namespace alamo::tactical::abilities
