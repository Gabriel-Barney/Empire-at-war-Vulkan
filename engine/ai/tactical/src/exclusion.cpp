#include "alamo/ai/tactical/exclusion.hpp"

#include <algorithm>
#include <cmath>

namespace alamo::ai::tactical {

bool exclusion_active(float range, bool moving) { return range > 0.0f && !moving; }

ExclusionVec2 harass_point(ExclusionVec2 enemy, ExclusionVec2 map_centre, ExclusionVec2 map_half, float enemy_weapon_range) {
    const float dx = map_centre.x - enemy.x, dy = map_centre.y - enemy.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    ExclusionVec2 p = enemy;
    if (len > 0.0f) {
        p.x += dx / len * enemy_weapon_range;
        p.y += dy / len * enemy_weapon_range;
    }
    p.x = std::clamp(p.x, map_centre.x - map_half.x, map_centre.x + map_half.x);
    p.y = std::clamp(p.y, map_centre.y - map_half.y, map_centre.y + map_half.y);
    return p;
}

}  // namespace alamo::ai::tactical
