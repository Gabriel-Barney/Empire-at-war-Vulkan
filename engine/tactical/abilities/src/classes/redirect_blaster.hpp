#pragma once

namespace alamo::tactical::abilities {

struct RedirectBlasterFields {
    float redirect_chance = 0.0f;
    float block_chance = 0.0f;
    float reaction_arc_deg = 360.0f;
    // MCX4_T10_RE_ANSWERS §12 (+0x184 / +0x188): the spread (degrees) of a blocked shot sent back, and whether an idle
    // victim turns toward a shot from outside the reaction arc. Ctor defaults not read [M: 0].
    float max_angle_deg = 0.0f;
    bool turn_to_unblockable = false;
};

}  // namespace alamo::tactical::abilities
