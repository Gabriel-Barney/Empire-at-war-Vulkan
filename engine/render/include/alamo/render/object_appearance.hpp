// alamo_render - what one sim object looks like: its springs, colour, pose and sub-object mask, each worked out from the
// object's snapshot and its type without a frame. SimInstanceBuilder (sim_view.hpp) walks the objects and keeps one
// ObjectSprings / PoseStorage / ObjectMask per id; the spans returned here point into those and last until the object's
// next update. The order retail applies each rule set in is stated at its declaration and nowhere else.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/render/light_pulse.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/stealth_fx.hpp"

namespace alamo::render {

// Four rules that do not read each other, stepped once per new sim tick, drawn or not. A new object starts converged.
struct ObjectSprings {
    // HideWhenFogged (0x53ddc0): 0 while kSnapFogHidden, else 1. Instant for Last_State_Visible_Under_FOW types (type
    // +0x88), which leave a ghost instead.
    SmoothSpring fog{1, 0};
    // Stealth (ABILITY_VISUALS 1.1, 0x592e80 / 0x714b40): 1 while kSnapStealthMeshes. The smooth time is the snapshot's
    // override (the 0.3 s break), else the type's Stealth_Transition_Time / Force_Cloak_Transition_In_Secs.
    StealthFx stealth;
    // #734 (0x437b60): 1 inside a nebula.
    SmoothSpring nebula;
    // #733 DYNAMIC_TRANSFORM (init 0x638050, service 0x638100 [H]): from the start colour and scale, after (int)(FPS x Delay)
    // frames, to the end ones (colour over Dynamic_Transform_Seconds, scale over 1 s, pack +0x50 = 1).
    SmoothSpring dyn_color[4];
    SmoothSpring dyn_scale;

    // The object's scale: DYNAMIC_TRANSFORM's (pack +0x40) in place of the type's (+0x658, 0x3ac530 [H]).
    float step(const SnapshotObject& o, const SnapshotTypeInfo* type, uint64_t tick, float fog_time);

private:
    bool initialized = false;
    uint64_t last_tick = 0;
    bool dyn_init = false;
    int32_t dyn_delay = 0;
    uint64_t dyn_tick = 0;
};

struct ObjectColor {
    materials::float4 light_scale;
    bool stealth_tinted = false, dynamic_transformed = false, bribed_tinted = false;
    bool nebula_tinted = false, weakness_cycled = false;
};

// LIGHT_SCALE of an object, and the scene settings it depends on. The model colour callback (0x3a0c20 [H]) multiplies, in
// this order:
//   1. fade x fog alpha (alpha only)
//   2. Stealth_Color / Force_Cloak_Color, by the stealth spring
//   3. the DYNAMIC_TRANSFORM colour
//   4. the owner's Bribed_Color
//   5. Nebula_Effect_Color, by the nebula spring (space)
// then one light effect replaces the RGB (0x392ba0): the Find_Weakness cycle, else a running light pulse. Last, the hovered
// object's RGB x Mouse_Over_Highlight_Scale.
struct ObjectLighting {
    std::vector<materials::float4> bribed_colors;
    std::optional<materials::float4> nebula_color;
    float weak_color[3] = {1.0f, -1.0f, -1.0f};
    float weak_phase = 0, weak_darken = 0;
    const std::map<uint64_t, LightPulse>* pulses = nullptr;  // by object id
    double pulse_now = 0;
    float hover_scale = 1.5f;

    // `amount`: how far the highlight has faded in (behaviour +0x44, 0..1).
    static float hover_brighten(float scale, float amount) { return 1.0f + (scale - 1.0f) * amount; }
    // #733 the occlusion silhouette (0x3a9630 [H]), none when the object has none: Occlusion_Silhouette_Enabled types, never a
    // death clone (object +0x3a0 bits 0x80 / 0x40) [M: the port's corpse is the death clone kept after the store object
    // went]. The owner's colour (0x33e340, or the MP player colour 0x281940) with alpha 0x80 (0x1f9590).
    static std::optional<materials::float4> silhouette(const SnapshotObject& o, const SnapshotTypeInfo* type,
                                                        const SnapshotTypeTable& table);
    ObjectColor evaluate(const SnapshotObject& o, const SnapshotTypeInfo* type, const ObjectSprings& springs, bool hovered) const;
};

// Bones in model space; empty = the bind pose.
struct ObjectPose {
    std::span<const assets::Mat3x4> bones;
    bool holster = false, turret = false;
};

// #728 On top of the object's animated pose, in this order: HOLSTER_WEAPON (0x635950 [H]) offsets its bone between the
// holstered and drawn translations, in the bone's own frame [M]; TurretBehavior yaws the turret bone and pitches the barrel
// bone with their subtrees.
struct PoseStorage {
    std::vector<assets::Mat3x4> holster, turret;
    ObjectPose apply(const SnapshotObject& o, const SnapshotTypeInfo* type, const GpuModel& model,
                     std::span<const assets::Mat3x4> animation);
};

// The pose of hardpoint `h`'s Model_To_Attach: its own animation, then its turret (slew 0x381ff0 [H]). `angles`: pitch and yaw
// of every hardpoint in the snapshot, this object's from `hardpoint_first`.
ObjectPose attachment_pose(const GpuModel& model, const HardpointLayout& layout, uint32_t h, size_t hardpoint_first,
                           std::span<const float> angles, std::span<const assets::Mat3x4> animation,
                           std::vector<assets::Mat3x4>& storage);

// Particle proxy groups (particle_emitter_groups bits) a script hides or shows. A hide wins over a show.
struct EmitterOverride {
    uint8_t show = 0, hide = 0;
};

struct MaskInputs {
    std::span<const uint8_t> bones = {};              // the clip's per-bone visibility (another size: ignored)
    std::span<const SnapshotMuzzle> muzzles = {};     // this object's, its hardpoints' included
    std::span<const std::string> hidden_meshes = {};  // Hide_Sub_Object
    EmitterOverride emitters = {};                    // Show_Emitter
    std::string_view hidden_proxy = {};               // a spent flame thrower's proxy (#1294, 0x7061b0)
};

struct MaskResult {
    std::span<const uint8_t> hidden;
    std::optional<materials::float4> shield_color;  // every MeshShield material of a BASE_SHIELD generator (0x56b2d0)
    uint32_t bone_hidden_meshes = 0, muzzle_meshes = 0, stealth_hardpoints_hidden = 0;
    uint32_t script_hidden_meshes = 0, hidden_proxies = 0, shield_meshes = 0;
    bool stealthed = false, script_emitters = false, engine_glow_changed = false;
};

// Which sub-objects of the model are hidden (1), meshes then proxies. Each rule overrides the ones before it:
//   1. the hardpoint mask (HardpointVisibility)
//   2. the clip's per-bone visibility: hides, meshes and proxies by their own bone
//   3. the unit's own muzzle flashes: show
//   4. stealth (ABILITIES_HARDPOINTS 3.7): BASEMESH hidden, STEALTH shown, then every hardpoint mesh hidden (0x3a8140)
//   5. Hide_Sub_Object: hides
//   6. Show_Emitter's particle groups, except pe / pte on a SimpleSpace unit, whose glow rule re-applies them every service [M]
//   7. the hidden proxy
//   8. the shield look (#733): BASE_SHIELD Set_State (0x56b540 [H]) shows SHIELD and shield_cone with the shield, Set_Shield
//      (0x549810 [H]) hides Shield_Sub_Mesh while it is down
//   9. the SimpleSpace engine glow (engine_glow)
struct ObjectMask {
    int alt = 0;                    // applied _ALTn index (obj +0x300 / model +0xc4)
    std::vector<uint8_t> combined;  // the mask once a rule after the first changed it (use_combined)
    bool use_combined = false;
    std::vector<float> glow_color;  // per proxy, the engine glow's tint (Instance::proxy_color)
    float glow_seconds = 0;

    std::span<const uint8_t> hidden(const HardpointVisibility& vis) const {
        return use_combined ? std::span<const uint8_t>(combined) : vis.mask();
    }
    MaskResult apply(const SnapshotObject& o, const SnapshotTypeInfo* type, const GpuModel& model,
                     const HardpointVisibility& vis, const MaskInputs& inputs);
};

// The mask of hardpoint `h`'s Model_To_Attach: the model's own with that hardpoint's muzzle flashes shown. Empty while none
// shows. Adds the shown meshes to `muzzle_meshes`.
std::span<const uint8_t> attachment_mask(const GpuModel& model, uint32_t h, std::span<const SnapshotMuzzle> muzzles,
                                         std::vector<uint8_t>& storage, uint32_t& muzzle_meshes);

}  // namespace alamo::render
