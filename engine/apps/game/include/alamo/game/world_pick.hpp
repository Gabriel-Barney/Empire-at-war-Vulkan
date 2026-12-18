// refixf t08 / #1916 (07) (alamo_game): tactical world pick 0x36600 (legacy docs/re/HUD_GAPS.md §2.2; engine/ui
// picking.hpp pick_world) and immutable PublishedPickView for picking and box-selecting using displayed interpolated
// poses rather than live TacticalBattle positions.
//
// Presentation-side input: const reads at capture time only; nothing here writes sim state or feeds the per-tick CRC.
//   precise  the precise model test 0x38f900 (SPACE_AVOIDANCE §5) through movement::avoid_precise_segment.
//   sphere   Mouse_Collide_Override_Sphere_Radius (type +0x4e0) at the displayed object position.
//   skip     garrisoned objects (contained), Lua-hidden (script_hidden), fogged/stealthed enemy targets, corpses/death clones.
#pragma once
#ifdef ALAMO_GAME_HAVE_UI
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "alamo/objects/game_object_types_fwd.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/ui/picking.hpp"

namespace alamo::sim {
class BattleReadView;
class TacticalMode;
class TacticalBattle;
}  // namespace alamo::sim

namespace alamo::game {

// Render-free view of one object's displayed interpolated pose (populated from render::InterpolatedFrame::objects).
struct DisplayedPose {
    uint32_t id = 0;
    Vec3 position{};
    float yaw = 0.0f;
    bool visible = true;
};

// #1916 (07): immutable per-object pick, visibility, ownership, target-flag and formation facts captured at tick time.
struct PublishedPickObject {
    uint32_t id = 0;
    uint64_t handle = 0;  // 64-bit ObjectHandle::value (generation << 32 | slot) for reused-slot detection
    objects::TypeIndex type = objects::kNone;
    int32_t owner = -1;
    Vec3 position{};
    Vec3 facing{1.0f, 0.0f, 0.0f};
    Vec3 half_extents{5.0f, 5.0f, 5.0f};
    float pick_radius = 0.0f;  // Mouse_Collide_Override_Sphere_Radius

    // Visibility facts
    bool fog_hidden = false;
    bool script_hidden = false;
    bool stealthed = false;
    bool contained = false;  // garrisoned inside another object -> skipped by world pick

    // Target / ownership / category flags
    bool alive = false;
    bool active = false;
    bool selectable = false;
    bool not_really_selectable = false;
    bool enemy_to_local = false;
    bool ally_to_local = false;
    bool has_hardpoints = false;
    bool is_structure = false;
    bool is_hero = false;
    bool is_corpse = false;
    bool is_death_clone = false;

    // Squad & formation facts
    objects::ObjectId squad_container = objects::kNoObjectId;
    uint32_t fleet_group_id = 0;
    bool fleet_group_locked = false;
    float formation_offset_x = 0.0f;
    float formation_offset_y = 0.0f;
};

// Immutable battle pick snapshot captured alongside poses on the simulation owner.
struct PublishedPickView {
    uint64_t tick = 0;
    uint64_t generation = 0;
    uint64_t mode_instance = 0;
    int32_t local_player = -1;
    bool space = true;
    bool fleet_groups_enabled = false;
    std::vector<int32_t> hostile_players;  // sorted
    std::vector<PublishedPickObject> objects;  // sorted ascending by id
    std::array<std::vector<uint32_t>, 10> control_groups;  // local player's control groups 0..9 (sorted)

    const PublishedPickObject* find(uint32_t id) const;
    bool is_enemy(int32_t player) const;
    bool pickable_target(const PublishedPickObject& o) const;
    bool selectable_by_local(const PublishedPickObject& o) const;
    void squad_members(uint32_t id, std::vector<uint32_t>& out) const;
    std::span<const uint32_t> control_group(uint8_t slot) const;
    size_t retained_bytes() const;
};

// Mouse_Collide_Override_Sphere_Radius per type (0 when unset / not positive / not finite).
std::vector<float> mouse_sphere_radii(const objects::GameObjectTypes& types);

// Captures an immutable PublishedPickView from the top tactical mode + BattleReadView (const reads only).
PublishedPickView capture_pick_view(const sim::TacticalMode& mode, const sim::BattleReadView* battle,
                                    const objects::GameObjectTypes& types, std::span<const float> radii,
                                    int32_t local_player,
                                    const std::function<bool(objects::ObjectId)>& script_hidden = {},
                                    uint64_t tick = 0, uint64_t generation = 0, uint64_t mode_instance = 0,
                                    const std::array<std::vector<uint32_t>, 10>* control_groups = nullptr);

// Picks the nearest visible target in `view` using `displayed_poses` (the displayed interpolated frame!),
// falling back to capture pose only for objects absent from `displayed_poses`.
// Optional `precise` callback runs per-candidate mesh testing at the displayed pose.
std::optional<ui::PickHit> pick_displayed_world(
    const PublishedPickView& view, std::span<const DisplayedPose> displayed_poses, const ui::View& camera_view,
    const tactical::Ray& ray, uint32_t ignore = tactical::kNoEntity,
    const std::function<ui::PreciseOutcome(const PublishedPickObject&, const Vec3& displayed_pos,
                                           const tactical::Ray&, float& t)>& precise = {});

// Box-selects local selectable units in `view` using their displayed interpolated positions (expanding squads).
std::vector<uint32_t> box_select_displayed(const PublishedPickView& view,
                                           std::span<const DisplayedPose> displayed_poses, const ui::View& camera_view,
                                           const ui::DragRect& rect);

// Builds ui::WorldPickTests backed by an immutable PublishedPickView + displayed poses (zero live BattleReadView reads).
ui::WorldPickTests displayed_pick_tests(std::shared_ptr<const PublishedPickView> view, std::span<const DisplayedPose> displayed_poses,
                                        const sim::TacticalMode* precise_mode = nullptr);
ui::WorldPickTests displayed_pick_tests(const PublishedPickView& view, std::span<const DisplayedPose> displayed_poses,
                                        const sim::TacticalMode* precise_mode = nullptr);

// Legacy pick tests over `mode` (and `battle` for the garrison skip; may be null).
ui::WorldPickTests tactical_pick_tests(const sim::TacticalMode& mode, const sim::TacticalBattle* battle,
                                       std::span<const float> radii,
                                       std::function<bool(objects::ObjectId)> script_hidden = {});

}  // namespace alamo::game
#endif
