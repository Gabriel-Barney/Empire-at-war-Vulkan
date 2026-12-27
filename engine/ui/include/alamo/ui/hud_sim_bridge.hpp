// Header-only glue from the R1 render snapshot (engine/render sim_snapshot.hpp) to HudUnit records. Include it
// only from code that links alamo_render_sim (the app); alamo_ui_hud itself does not depend on render.
//
//   render::interpolate(prev, curr, alpha, mode, frame);                 // the frame the renderer draws
//   ui::hud_units_from_frame(frame, owner_color, selection, groups, hovered, radius, units);
//   hud.build(hud_frame, units, hud_types);                              // hud_types = build_hud_type_table(types)
//
// Read-only: the snapshot is an immutable copy of a finished tick; `selection` is the synced selection the host
// also gives OrderTranslator::set_selection (ascending ids), `control_group(id)` the synced group of an id (-1).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "alamo/render/sim_snapshot.hpp"
#include "alamo/ui/hud_world.hpp"

namespace alamo::ui {

// Shield fraction source until R1 exposes shields in the snapshot (open item): -1 = no bar.
using HudShieldFn = std::function<float(const render::SnapshotObject&)>;
// The colour of the object's owner (SnapshotTypeTable::owner_color), not its hull's (SnapshotObject::team_color).
using HudOwnerColorFn = std::function<materials::float4(const render::SnapshotObject&)>;

inline void hud_units_from_frame(const render::InterpolatedFrame& frame, const HudOwnerColorFn& owner_color,
                                 std::span<const uint32_t> selection,
                                 const std::function<int8_t(uint32_t)>& control_group, uint32_t hovered,
                                 const std::function<float(objects::TypeIndex)>& radius, std::vector<HudUnit>& out,
                                 const HudShieldFn& shield = {}) {
    out.clear();
    out.reserve(frame.objects.size());
    auto to8 = [](float f) { return static_cast<uint8_t>(std::lround(std::clamp(f, 0.0f, 1.0f) * 255.0f)); };
    for (const render::SnapshotObject& o : frame.objects) {  // ascending id
        if ((o.flags & (render::kSnapDying | render::kSnapDeathClone)) != 0 || o.fade <= 0.0f) continue;
        HudUnit& u = out.emplace_back();  // built in place (no copy of the record)
        const auto oid = static_cast<uint32_t>(o.id);  // objects::ObjectId is signed; ids are >= 1
        u.id = oid;
        u.type = o.type;
        u.owner = o.owner;
        u.position = {o.position.x, o.position.y, o.position.z};
        u.radius = radius ? radius(o.type) : 0.0f;
        u.health = o.health_fraction;
        u.shield = shield ? shield(o) : -1.0f;
        u.control_group = control_group ? control_group(oid) : int8_t{-1};
        u.selected = std::binary_search(selection.begin(), selection.end(), oid);
        u.hovered = oid == hovered;
        const materials::float4 owner = owner_color(o);
        u.team_color = {to8(owner.x), to8(owner.y), to8(owner.z), 255};
        u.yaw_deg = static_cast<float>(std::atan2(o.facing.y, o.facing.x) * 57.29577951308232);  // radar icon turn
        u.jammed = frame.current().jamming.is_jammed(o.id);  // R5: the radar drops hostile jammed blips (tactical_hud.cpp)
        u.stealthed = frame.current().jamming.is_stealthed(o.id);  // R5: ... and hostile stealthed ones
        u.script_hidden = o.script_hidden;  // ... and Lua-hidden ones
        u.fog_hidden = (o.flags & render::kSnapFogHidden) != 0;  // ... and fog-hidden ones
        u.contained = (o.flags & render::kSnapContained) != 0;   // ... and garrisoned / transported ones
        u.background = (o.flags & render::kSnapBackground) != 0;  // #1069: a white radar icon
    }
}

}  // namespace alamo::ui
