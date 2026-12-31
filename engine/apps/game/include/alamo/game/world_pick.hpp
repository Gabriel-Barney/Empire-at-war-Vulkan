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
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "alamo/commands/events.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/objects/game_object_types_fwd.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/ui/picking.hpp"

namespace alamo::sim {
class BattleReadView;
class TacticalMode;
class TacticalBattle;
}  // namespace alamo::sim

namespace alamo::tactical::movement {
struct AvoidModel;
}

namespace alamo::game {

// Render-free view of one object's displayed interpolated pose (populated from render::InterpolatedFrame::objects).
struct DisplayedPose {
    uint32_t id = 0;
    Vec3 position{};
    float yaw = 0.0f;
    bool visible = true;
};

// The sphere an object is picked by where its mesh is missed (0x36600): radius Mouse_Collide_Override_Sphere_Radius (0: none)
// around the object's position raised by its type's Ranged_Target_Z_Adjust (0x398440).
struct MouseSphere {
    float radius = 0.0f, raise = 0.0f;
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
    MouseSphere sphere;
    // The mesh the cursor is tested against, as TacticalMode::obstacle_of gives it (null: no model data, the box stands in).
    std::shared_ptr<const tactical::movement::AvoidModel> model;
    float scale = 1.0f;
    bool skip_shield = false;

    // Visibility facts
    bool fog_hidden = false;
    bool script_hidden = false;
    bool marker = false;  // Is_Marker: a map marker is not drawn, so the cursor never finds it (#2281)
    bool stealthed = false;
    bool contained = false;  // garrisoned inside another object -> skipped by world pick

    // Target / ownership / category flags
    bool alive = false;
    bool active = false;
    bool selectable = false;
    bool select_all = false;  // the local player's: sim::SimHost::select_all_candidate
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

    // #1934: land & general interaction facts captured on owner (zero live BattleReadView reads on presentation)
    bool has_movement = false;
    uint32_t movement_mask = 0;
    bool sellable = false;
    int32_t sell_refund = -1;
    bool has_abilities = false;
    bool can_repair_hardpoints = false;
    bool garrison_holder = false;
    bool can_be_garrisoned = false;
    uint32_t special_weapon_source = 0;  // the local space weapon that can target this object
    float drop_half_x = 0.0f;
    float drop_half_y = 0.0f;
};

// HUD_GAPS §1.2: one hard point a hovered ship shows a reticle for: targetable, and not an enemy's disabled one.
struct ReticleHardpoint {
    uint32_t ship = 0, index = 0;
    ui::Vec3 offset{};     // from the ship, before its facing
    float health = 1.0f;   // 0..1
    uint8_t kind = 0;      // HardpointKind
    bool disabled = false;
    bool repairing = false;  // by the local player
};
// Appends `ship`'s in index order.
void read_reticle_hardpoints(const sim::BattleReadView& battle, uint32_t ship, int32_t local_player, std::vector<ReticleHardpoint>& out);

struct PublishedCircleObstacle {
    Vec3 center{};
    float radius = 0.0f;
};

struct PublishedReserveInfo {
    objects::ObjectId galactic_id = objects::kNoObjectId;
    uint32_t type = objects::kNone;
    commands::RejectReason block_reason = commands::RejectReason::None;
    sim::LandDropShape shape;
    std::vector<uint32_t> member_movement_masks;
};

struct PublishedDropBlocker {
    uint32_t id = 0;
    sim::DropBox box;
};

struct PublishedAbilityRadii {
    uint32_t unit_id = 0;
    uint8_t ability_type = 0;
    float effective = 0.0f;
    float decal = 0.0f;
};

struct PublishedLandTargeting {
    bool bombing_run_available = false;
    objects::TypeIndex bombing_run_bomber_type = objects::kNone;
    bool bombardment_shown = false;
    objects::TypeIndex bombardment_ship_type = objects::kNone;
    float player_drop_yaw = 0.0f;  // space: the entry facing (BattleReadView::space_drop_facing_deg)
    bool has_playable_box = false;
    float playable_min_x = 0.0f;
    float playable_min_y = 0.0f;
    float playable_max_x = 0.0f;
    float playable_max_y = 0.0f;
    bool use_reinforcement_points = false;
    std::vector<PublishedReserveInfo> reserves;
    std::vector<PublishedCircleObstacle> base_shields;
    std::vector<PublishedCircleObstacle> bombing_preventions;
    std::vector<sim::LandDropRadiusObject> drop_radii;
    std::vector<PublishedDropBlocker> drop_blockers;
    std::vector<PublishedAbilityRadii> ability_radii;
    std::vector<uint64_t> garrison_pairs;  // sorted (uint64_t(unit_id) << 32) | holder_id
};

// Immutable battle pick snapshot captured alongside poses on the simulation owner.
struct PublishedPickView {
    uint64_t tick = 0;
    uint64_t generation = 0;
    uint64_t mode_instance = 0;
    int32_t local_player = -1;
    bool space = true;
    bool fleet_groups_enabled = false;
    bool fog_setup_phase = false;
    bool special_weapons_allowed = false;
    std::vector<int32_t> hostile_players;  // sorted
    std::vector<PublishedPickObject> objects;  // sorted ascending by id
    std::vector<ReticleHardpoint> hardpoints;  // space: the ships the local player can see, ascending by ship, index
    std::array<std::vector<uint32_t>, 10> control_groups;  // local player's control groups 0..9 (sorted)
    PublishedLandTargeting land_targeting;

    const PublishedPickObject* find(uint32_t id) const;
    std::span<const ReticleHardpoint> hardpoints_of(uint32_t ship) const;
    bool is_enemy(int32_t player) const;
    bool pickable_target(const PublishedPickObject& o) const;
    bool selectable_by_local(const PublishedPickObject& o) const;
    void squad_members(uint32_t id, std::vector<uint32_t>& out) const;
    std::span<const uint32_t> control_group(uint8_t slot) const;
    // The units Select All takes, ascending; the squad or squadron decides for its members.
    std::vector<uint32_t> select_all_ids() const;
    bool can_garrison(uint32_t unit, uint32_t holder) const;
    bool sw_can_target(uint32_t weapon, uint32_t target) const;
    bool setup_drop_clear(uint32_t unit, float x, float y) const;
    bool bombardment_target_valid(Vec3 target, const std::function<bool(float, float)>& fog_visible) const;
    bool bombing_run_target_valid(Vec3 target, const std::function<bool(float, float)>& fog_visible) const;
    commands::RejectReason reinforce_block(objects::ObjectId galactic_id) const;
    const PublishedReserveInfo* find_reserve(objects::ObjectId galactic_id) const;
    bool land_drop_valid(objects::ObjectId galactic_id, float x, float y,
                         const std::function<bool(float, float)>& fog_visible,
                         const std::function<bool(float, float, uint32_t)>& passable_at) const;
    std::optional<std::pair<float, float>> ability_radii(uint32_t unit, uint8_t ability_type) const;
    size_t retained_bytes() const;
};

// Per type; radius 0 when unset / not positive / not finite.
std::vector<MouseSphere> mouse_spheres(const objects::GameObjectTypes& types);

// Captures an immutable PublishedPickView from the top tactical mode + BattleReadView (const reads only).
PublishedPickView capture_pick_view(const sim::TacticalMode& mode, const sim::BattleReadView* battle,
                                    const objects::GameObjectTypes& types, std::span<const MouseSphere> spheres,
                                    int32_t local_player,
                                    const std::function<bool(objects::ObjectId)>& script_hidden = {},
                                    uint64_t tick = 0, uint64_t generation = 0, uint64_t mode_instance = 0,
                                    const std::array<std::vector<uint32_t>, 10>* control_groups = nullptr,
                                    uint32_t space_weapon = 0);

// Picks the nearest visible target in `view` using `displayed_poses` (the displayed interpolated frame!),
// falling back to capture pose only for objects absent from `displayed_poses`. The rule is displayed_pick_tests': the mesh,
// then the sphere. `skip` (optional): objects the caller does not want, tested before any hit.
std::optional<ui::PickHit> pick_displayed_world(
    const PublishedPickView& view, std::span<const DisplayedPose> displayed_poses, const ui::View& camera_view,
    const tactical::Ray& ray, const std::function<bool(const PublishedPickObject&)>& skip = {});

// Box-selects local selectable units in `view` using their displayed interpolated positions (expanding squads).
std::vector<uint32_t> box_select_displayed(const PublishedPickView& view,
                                           std::span<const DisplayedPose> displayed_poses, const ui::View& camera_view,
                                           const ui::DragRect& rect);

// Builds ui::WorldPickTests backed by an immutable PublishedPickView + displayed poses (zero live BattleReadView reads).
ui::WorldPickTests displayed_pick_tests(std::shared_ptr<const PublishedPickView> view, std::span<const DisplayedPose> displayed_poses);

// Pick tests over the live `mode`: map markers are skipped, and with `battle` (may be null) garrisoned objects and the enemies
// `local_player` cannot see (#2276), as in PublishedPickView::pickable_target.
ui::WorldPickTests tactical_pick_tests(const sim::TacticalMode& mode, std::shared_ptr<const sim::BattleReadView> battle,
                                       std::span<const MouseSphere> spheres,
                                       std::function<bool(objects::ObjectId)> script_hidden = {}, int32_t local_player = -1);

// #2284: the selection that `ev` will make, without waiting for the simulation's tick: a Select's ids, the living members of a
// recalled control group, or everything Select All takes. Nothing for other events. Retail shows it at once, in a pause too.
std::optional<std::vector<uint32_t>> predicted_selection(const commands::EventData& ev, const PublishedPickView* view,
                                                         const SelectionReconciler& local);

}  // namespace alamo::game
#endif
