#pragma once

#include "alamo/render/sim_snapshot.hpp"
#include "alamo/tactical/geometry.hpp"

namespace alamo_game_app {

// A company marker can remain drawable outside the playable area. Test the subject, not the eye:
// an orbit can legitimately look into the battle from across the map boundary.
inline bool land_demo_subject(const alamo::render::SnapshotObject& o, const alamo::tactical::Aabb& bounds) {
    using namespace alamo::render;
    constexpr uint8_t hidden = kSnapDying | kSnapDeathClone | kSnapCorpse | kSnapContained | kSnapFogHidden;
    return (o.flags & (hidden | kSnapDrawable)) == kSnapDrawable &&
           o.position.x >= bounds.min.x && o.position.x <= bounds.max.x &&
           o.position.y >= bounds.min.y && o.position.y <= bounds.max.y;
}

}  // namespace alamo_game_app
