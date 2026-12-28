// #810 (architecture roadmap #794, phase A2): the battle read view - the one read-only interface presentation code uses
// to look at a battle, instead of TacticalBattle's combat() / movement() / abilities() accessors.
//
//   BattleReadView      const queries only; nothing here changes battle state or is read by the simulation.
//   LiveBattleReadView  the adapter over a running TacticalBattle (one pointer; build one per frame or keep one).
//
// The other adapter is a hand-built view for tests: alamo/test/stub_battle_view.hpp (engine/test_support), so a
// presentation test needs no campaign or session. A query a reader needs is added here, to both adapters, rather than
// reached through a battle subsystem. Presentation reads run between ticks (the battle is not ticking).
// #811: the whole game host (engine/apps/game app/ and src/) reads battle subsystems only through this view.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "alamo/sim/battle_presentation.hpp"
#include "alamo/sim/fleet_groups.hpp"
#include "alamo/tactical/abilities/ability_display.hpp"
#include "alamo/sim/battle_visuals.hpp"
#include "alamo/tactical/abilities/space_fields.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/combat/hero_clash.hpp"
#include "alamo/tactical/combat/weather.hpp"
#include "alamo/tactical/fog/fog_of_war.hpp"
#include "alamo/tactical/hangar/contents.hpp"
#include "alamo/tactical/movement/passability.hpp"
#include "alamo/tactical/movement/space_path.hpp"
#include "alamo/tactical/movement/unit_view.hpp"

namespace alamo::terrain {
struct MapData;
}

namespace alamo::galactic {
struct BattleRequest;
}

namespace alamo::sim {

class TacticalMode;
class BattleRecords;
struct BattleStats;
struct DropBox;
struct LandDropRadiusObject;
struct LandDropShape;

class TacticalBattle;

class BattleReadView {
public:
    using ObjectId = objects::ObjectId;
    using IconLink = presentation::IconLink;
    using UnitHudStatus = presentation::UnitHudStatus;
    using SidebarFeed = presentation::SidebarFeed;
    using Reserve = presentation::Reserve;
    using QueuedOrder = presentation::QueuedOrder;
    using BuildOptionInfo = presentation::BuildOptionInfo;

    virtual ~BattleReadView() = default;

    // --- players and diplomacy ---
    virtual bool is_enemy(int32_t a, int32_t b) const = 0;          // CombatSystem::is_enemy (battle diplomacy)
    virtual bool is_ally(int32_t a, int32_t b) const = 0;           // relation 0, a player with itself too
    virtual float population_used(int32_t player) const = 0;
    virtual float population_cap(int32_t player) const = 0;         // < 0: no cap (#1039: land has one, §3.3)
    virtual bool fleet_cohesion(uint8_t player) const = 0;
    virtual uint32_t frame() const = 0;

    // --- battle outcome, retreat and event cues ---
    virtual bool finished() const = 0;
    virtual bool end_hold_active() const = 0;
    virtual uint32_t end_hold_frames_left() const = 0;
    virtual int32_t retreat_refusal(int32_t player) const = 0;
    virtual int32_t retreating_player() const = 0;
    virtual float retreat_seconds_left() const = 0;
    virtual int32_t control_point_timer() const = 0;
    virtual int32_t control_point_leader() const = 0;
    virtual ObjectId lead_object() const = 0;
    virtual ObjectId galactic_unit(ObjectId id) const = 0;
    virtual std::span<const presentation::StationUpgrade> station_upgrades() const = 0;
    virtual bool engine_moving(float speed) const = 0;

    // --- map, camera and visibility ---
    virtual const terrain::MapData& map() const = 0;
    virtual uint32_t terrain_type() const = 0;
    virtual uint32_t environment_index() const = 0;
    virtual const tactical::combat::WeatherData* weather_data() const = 0;
    virtual Vec3 start_look_at(const TacticalMode& mode, int32_t player) const = 0;
    virtual int32_t world_clip_type(ObjectId id) const = 0;
    virtual bool bombing_run_in_progress(int32_t player) const = 0;
    virtual bool bombing_run_camera(int32_t player, presentation::BombingRunCamera& out) const = 0;
    virtual bool fog_type_hidden(int32_t player, objects::TypeIndex type, int32_t owner, const Vec3& position, bool force) const = 0;
    virtual bool fog_setup_phase() const = 0;
    virtual const tactical::fog::FogGrid* fog_grid(int32_t player) const = 0;

    // --- targeting and deployment ---
    virtual bool can_garrison(ObjectId unit, ObjectId holder) const = 0;
    virtual bool sw_can_target(const TacticalMode& mode, ObjectId weapon, ObjectId target) const = 0;
    virtual bool tsw_planet_ok() const = 0;
    virtual LandDropShape land_drop_shape(uint32_t company_type) const = 0;
    virtual float player_drop_yaw(int32_t player) const = 0;
    virtual float space_drop_facing_deg(int32_t player) const = 0;
    virtual bool setup_drop_clear(const TacticalMode& mode, ObjectId unit, float x, float y) const = 0;
    virtual bool reinforce_point_ok(const TacticalMode& mode, int32_t player, ObjectId galactic_id, float x, float y) const = 0;
    virtual bool use_reinforcement_points() const { return false; }
    virtual std::vector<LandDropRadiusObject> land_drop_radius_objects(const objects::ObjectStore&, int32_t) const;
    virtual bool land_drop_blocker(const objects::ObjectStore&, objects::ObjectHandle, bool, DropBox&) const { return false; }
    virtual void drop_half_extents(uint32_t, float& hx, float& hy) const { hx = hy = 0.0f; }

    struct Victory {
        int32_t player;
        uint8_t type;
        bool silent;
    };
    virtual std::optional<Victory> victory() const = 0;
    virtual const galactic::BattleRequest* battle_request() const = 0;
    virtual bool land_raid() const = 0;
    virtual const BattleRecords* tick_records() const = 0;
    virtual std::optional<int32_t> sell_refund(const objects::ObjectStore& store, uint8_t player, ObjectId id) const = 0;
    virtual std::vector<FleetGroups::LockedMove> fleet_move_preview(const TacticalMode& mode, uint8_t player,
                                                    std::span<const ObjectId> units, float x, float y, float facing) const = 0;

    // --- units ---
    virtual std::vector<IconLink> icon_links() const = 0;           // ascending unit id
    virtual UnitHudStatus unit_hud_status(ObjectId id) const = 0;
    virtual bool unit_bribed(ObjectId id) const = 0;                // unit_hud_status(id).bribed alone (every object, every tick)
    virtual bool can_attack(ObjectId id) const = 0;                 // CombatSystem: has a live weapon
    virtual bool has_movement(ObjectId id) const = 0;               // MovementSystem: a movable unit
    virtual tactical::movement::UnitView movement_view(ObjectId id) const = 0;  // has_movement(id) first
    std::optional<tactical::movement::UnitView> movement(ObjectId id) const {
        if (!has_movement(id)) return std::nullopt;
        return movement_view(id);
    }
    // movement_view(id).speed without building the view
    virtual float movement_speed(ObjectId id) const { return movement_view(id).speed; }
    virtual std::span<const tactical::movement::V2> land_path(ObjectId id) const = 0;
    virtual std::span<const tactical::movement::SpaceWaypoint> space_path(ObjectId id) const = 0;
    // Orders that can coexist with movement. current_target() also includes automatic fire.
    struct ActiveOrders {
        ObjectId attack_target = objects::kNoObjectId;
        int32_t hardpoint = -1;
        int32_t pending_ability = -1;
        ObjectId ability_target = objects::kNoObjectId;
    };
    virtual ActiveOrders active_orders(ObjectId) const { return {}; }
    virtual std::vector<QueuedOrder> queued_orders(ObjectId unit) const = 0;
    // Between ticks only. The text in the display state is borrowed from the ability data.
    virtual std::optional<tactical::abilities::AbilityDisplay> ability_display(ObjectId id, uint8_t type) const = 0;
    struct AbilityRadii { float effective, decal; };
    std::optional<AbilityRadii> ability_radii(ObjectId id, uint8_t type) const {
        const auto* r = ability_record(id, type);
        if (!r) return std::nullopt;
        return AbilityRadii{r->effective_radius, r->area_effect_decal_distance};
    }
    bool can_enable_autofire(ObjectId id, uint8_t type) const {
        if (!has_ability(id, type) || ability_autofire(id, type)) return false;
        const auto* r = ability_record(id, type);
        return r && r->supports_autofire;
    }
    ObjectId ability_target(ObjectId id, uint8_t type) const {
        const auto* r = ability_record(id, type);
        return r ? special_target(id, r->gui_name_crc) : objects::kNoObjectId;
    }
    virtual float bribe_cost(std::span<const uint32_t> users, ObjectId target) const = 0;
    virtual const tactical::abilities::SpecialAbilityDesc* spent_flame(ObjectId id) const = 0;

    // --- sidebar and garrison ---
    virtual void sidebar_feed(int32_t player, SidebarFeed& out) const = 0;
    virtual float garrison_respawn(int32_t player) const = 0;       // -1: no re-delivery timer

    // --- reinforcements and fleet groups ---
    virtual std::vector<Reserve> reserves(int32_t player) const = 0;
    virtual commands::RejectReason reinforce_block(int32_t player, ObjectId galactic_id) const = 0;
    virtual bool fleet_groups_enabled() const = 0;
    virtual std::span<const FleetGroup> fleet_groups() const = 0;  // creation order
    virtual const FleetGroup* fleet_group(uint16_t id) const = 0;   // null: none

    // --- skirmish production ---
    virtual bool production_enabled() const = 0;
    virtual std::vector<BuildOptionInfo> station_build_options(const objects::ObjectStore& st, int32_t player,
                                                               ObjectId builder) const = 0;
    virtual std::span<const tactical::hangar::BuildOrder> production_queue(int32_t player) const = 0;  // queue order
    virtual int32_t tactical_price(objects::TypeIndex type) const = 0;

    // --- special weapons ---
    virtual bool bombing_run_available(int32_t player) const = 0;
    virtual float bombing_run_cooldown_fraction(int32_t player) const = 0;
    virtual bool bombardment_shown(int32_t player) const = 0;
    virtual bool bombardment_available(int32_t player) const = 0;
    virtual float bombardment_recharge(int32_t player) const = 0;
    virtual bool special_weapons_allowed(int32_t player) const = 0;
    // #1511 the land strike picks (tactical_targeting.hpp): a point's validity for the player's bombing run /
    // bombardment, and the striking type whose SFX the pick plays (objects::kNone: no record).
    virtual bool bombing_run_target_valid(int32_t player, ::alamo::Vec3 target) const = 0;
    virtual bool bombardment_target_valid(int32_t player, ::alamo::Vec3 target) const = 0;
    virtual objects::TypeIndex bombing_run_bomber_type(int32_t player) const = 0;
    virtual objects::TypeIndex bombardment_ship_type(int32_t player) const = 0;
    virtual ObjectId first_tsw() const = 0;                         // kNoObjectId: none
    virtual int32_t tsw_state(ObjectId tsw) const = 0;              // < 0: not a TSW

    // --- retreat ---
    virtual int32_t retreat_block(int32_t player) const = 0;        // 0: a retreat may start
    virtual bool retreat_cancellable(int32_t player) const = 0;
    virtual float retreat_allowed_progress(int32_t player) const = 0;
    virtual float retreat_countdown_progress() const = 0;           // < 0: no countdown running

    // --- #811: the game host's remaining reads (each forwards one const read of the battle or a battle subsystem) ---
    // battle
    virtual bool is_space() const = 0;
    virtual ObjectId contained_by(ObjectId id) const = 0;           // garrison / thief holder; kNoObjectId: none

    // combat (CombatSystem)
    virtual bool has_combat_unit(ObjectId id) const = 0;
    virtual size_t combat_unit_count() const = 0;
    virtual ObjectId combat_unit_at(size_t index) const = 0;        // ascending id (index < combat_unit_count())
    virtual int32_t combat_owner(ObjectId id) const = 0;
    virtual uint32_t combat_flags(ObjectId id) const = 0;
    virtual uint32_t combat_desc_index(ObjectId id) const = 0;      // UnitDesc index into combat_data().units
    virtual const tactical::combat::CombatData& combat_data() const = 0;
    virtual tactical::Vec3 combat_position(ObjectId id) const = 0;
    virtual tactical::Vec3 combat_facing(ObjectId id) const = 0;
    virtual float health(ObjectId id) const = 0;
    virtual float max_health(ObjectId id) const = 0;
    virtual float shield_fraction(ObjectId id) const = 0;
    // #1238: a BASE_SHIELD object's shield is on (CombatSystem::base_shield_active; retail pack state 1, 0x56b540 [H]).
    virtual bool base_shield_on(ObjectId id) const = 0;
    virtual float target_radius(ObjectId id) const = 0;
    virtual ObjectId current_target(ObjectId id) const = 0;         // kNoObjectId: none
    virtual tactical::combat::CanHit can_hit(ObjectId attacker, ObjectId target) const = 0;
    virtual bool can_repair_hardpoints(ObjectId id) const = 0;
    virtual float station_weapon_readiness(ObjectId station) const = 0;  // CombatSystem::special_weapon_readiness; < 0: none
    virtual uint8_t fire_at_position_state(ObjectId id) const = 0;
    virtual uint32_t hardpoint_count(ObjectId id) const = 0;
    virtual ObjectId hardpoint_target(ObjectId id, uint32_t hp) const = 0;
    virtual bool hardpoint_destroyed(ObjectId id, uint32_t hp) const = 0;
    virtual bool hardpoint_targetable(ObjectId id, uint32_t hp) const = 0;
    virtual bool hardpoint_disabled(ObjectId id, uint32_t hp) const = 0;
    virtual tactical::combat::HardpointKind hardpoint_kind(ObjectId id, uint32_t hp) const = 0;
    virtual float hardpoint_max(ObjectId id, uint32_t hp) const = 0;
    virtual float hardpoint_health(ObjectId id, uint32_t hp) const = 0;
    virtual bool hardpoint_repaired_by(ObjectId id, uint32_t hp, int32_t player) const = 0;
    virtual bool hardpoint_world(ObjectId id, int32_t hp, tactical::Vec3& out) const = 0;
    virtual uint32_t live_hardpoints(ObjectId id, tactical::combat::HardpointKind kind) const = 0;
    // this tick's combat logs
    virtual std::span<const tactical::combat::DeathEvent> deaths() const = 0;
    virtual std::span<const tactical::combat::DamageEvent> damage_events() const = 0;
    virtual std::span<const tactical::combat::HitEvent> hit_events() const = 0;
    virtual std::span<const tactical::combat::ShotEvent> shot_events() const = 0;
    virtual std::string_view hardpoint_fire_sfx(int32_t hardpoint) const = 0;  // a ShotEvent's hardpoint type's Fire_SFXEvent
    virtual std::span<const tactical::combat::ObjectId> cough_events() const = 0;
    virtual std::span<const tactical::combat::HardpointEvent> hardpoint_events() const = 0;
    virtual std::span<const tactical::combat::CombatSystem::BaseShieldSetState> base_shield_set_states() const = 0;
    virtual size_t projectile_count() const = 0;
    virtual tactical::combat::ProjectileView projectile(size_t index) const = 0;  // serial order

    // movement (MovementSystem, HyperspaceDepartures)
    virtual std::vector<ObjectId> movement_unit_ids() const = 0;
    // A steering member's land team slot (forward, left), before its individual jiggle.
    virtual bool team_slot(ObjectId member, ObjectId& container, tactical::movement::V2& slot) const = 0;
    virtual const tactical::movement::PassabilityGrid& passability() const = 0;
    virtual uint32_t movement_mask(ObjectId id) const = 0;
    virtual bool hyperspace_departing(ObjectId id) const = 0;

    // abilities (AbilitySystem)
    virtual ObjectId container_of(ObjectId member) const = 0;       // the team container; kNoObjectId: none
    virtual std::span<const ObjectId> members_of(ObjectId container) const = 0;
    virtual bool ability_active(ObjectId id, uint8_t ability) const = 0;
    virtual bool has_ability(ObjectId id, uint8_t ability) const = 0;
    virtual bool ability_autofire(ObjectId id, uint8_t ability) const = 0;
    virtual const tactical::abilities::SpecialAbilityDesc* special_desc(uint32_t index) const = 0;             // null: none
    virtual ObjectId special_target(ObjectId id, uint32_t ability_name_crc) const = 0;
    virtual bool is_stealthed(ObjectId id, uint32_t frame) const = 0;
    virtual bool weather_affected(int32_t player) const = 0;
    virtual bool gravity_field_on(ObjectId generator) const = 0;
    virtual std::span<const tactical::abilities::AbilityActivation> ability_activations() const = 0;
    virtual std::span<const tactical::abilities::AbilityEvent> ability_events() const = 0;

    // special weapons (SpecialWeaponSystem; first_tsw above)
    virtual uint8_t special_weapon_kinds(ObjectId id) const = 0;
    virtual float special_weapon_readiness(ObjectId id, uint32_t frame) const = 0;  // < 0: no pack
    virtual float tsw_eta_seconds(ObjectId tsw, tactical::Vec3 position) const = 0;

    // fleet groups (FleetGroups; fleet_groups / fleet_group above)
    virtual const FleetGroup* fleet_group_of(ObjectId id) const = 0;  // null: none
    virtual uint16_t fleet_reserve_assignment(uint32_t reserve) const = 0;

    // land hero clashes (HeroClashManager)
    virtual std::span<const tactical::combat::HeroClashManager::Clash> hero_clashes() const = 0;
    virtual std::span<const tactical::combat::HeroClashManager::ActionClash> hero_action_clashes() const = 0;
    virtual std::span<const tactical::combat::HeroClashManager::EndEvent> hero_clash_ends() const = 0;
    // #655: the conversation lines queued (HeroClashManager::lines; read by count)
    virtual std::span<const tactical::combat::HeroClashManager::LineEvent> hero_clash_lines() const = 0;
    virtual const tactical::combat::HeroClashData* hero_clash_data() const = 0;

    // land weather (WeatherSystem)
    virtual bool weather_active() const = 0;
    virtual tactical::combat::WeatherType weather_type() const = 0;
    virtual float weather_intensity() const = 0;
    virtual float weather_lightning() const = 0;
    virtual float weather_fog_alpha() const = 0;

    // space fields (SpaceFieldIndex)
    virtual std::span<const tactical::abilities::SpaceField> space_fields() const = 0;
    virtual uint32_t field_kinds_at(float x, float y) const = 0;

    // capture points (CapturePointSystem)
    virtual bool capture_points_enabled() const = 0;  // false: no capture system (the queries below read empty)
    virtual size_t capture_point_count() const = 0;
    virtual ObjectId capture_point_at(size_t index) const = 0;
    virtual int32_t capture_owner(ObjectId point) const = 0;
    virtual int32_t capture_pending(ObjectId point) const = 0;      // -1: none
    virtual float capture_progress(ObjectId point) const = 0;
    // --- snapshot fill (#812: render::fill_snapshot, alamo/render/snapshot_fill.hpp) ---
    virtual ObjectLook object_look(ObjectId id) const = 0;
    virtual void weakness_marks(std::vector<ObjectId>& out) const = 0;
    virtual std::string_view ability_particle(ObjectId id, uint8_t type) const = 0;
    virtual bool turret_pose(ObjectId id, uint32_t hp, float& pitch, float& yaw) const = 0;
    virtual void beam_inputs(ObjectId id, std::vector<BeamInput>& out) const = 0;
    virtual uint32_t zap_source(ObjectId id) const = 0;
    virtual JammerLook jammer(ObjectId id) const = 0;
    virtual VisualEvents visual_events() const = 0;
    virtual void applied_specials(ObjectId id, std::vector<tactical::abilities::AppliedSpecialView>& out) const = 0;
    virtual EffectLook effect_look(ObjectId id, std::vector<tactical::abilities::AppliedSpecialView>& applied) const = 0;
    virtual ObjectId special_actor(ObjectId id, uint32_t special) const = 0;
    virtual std::span<const AttachedEffect> attached_effects() const = 0;  // damaged-smoke reports, report order
    virtual int32_t engines_online(ObjectId id) const = 0;          // < 0: no engine state; 0: engines off
    virtual uint32_t engine_reenable_frame(ObjectId id) const = 0;  // the timed engine disable's end (0: not timed)
    virtual std::string_view locomotor_token(uint32_t type) const = 0;  // the mode's *_LOCOMOTOR token ("" = none)
    virtual bool unit_attitude(ObjectId id, float& roll_rad, float& pitch_rad) const = 0;  // false: no attitude
    virtual bool map_placement_pose(ObjectId id, MapPlacementPose& out) const = 0;       // #335; false: none
    virtual float holster_draw(ObjectId id) const = 0;  // #728 HOLSTER_WEAPON bone: 1 drawn, 0 holstered, -1 none
    virtual bool has_fog() const = 0;                               // the battle runs fog of war
    virtual tactical::fog::FogRenderView fog_render_view(int32_t player) const = 0;  // has_fog() first
    virtual bool fog_allied(int32_t player, int32_t owner) const = 0;                // has_fog() first
    virtual bool fog_object_hidden(int32_t player, ObjectId id, bool force) const = 0;
    virtual bool pad_hidden(int32_t player, ObjectId id) const = 0;  // #1240 TacticalBattle::pad_hidden
    virtual bool fog_reinforce_overlay(int32_t player, std::vector<uint8_t>& out) const = 0;
    virtual bool fog_reinforce_source(int32_t player, tactical::fog::ReinforceOverlaySource& out) const = 0;

private:
    virtual const tactical::abilities::UnitAbilityRecord* ability_record(ObjectId id, uint8_t ability) const = 0;  // null: none
};

class LiveBattleReadView final : public BattleReadView {
public:
    explicit LiveBattleReadView(const TacticalBattle& b) : b_(&b) {}
    const TacticalBattle& battle() const { return *b_; }

    bool is_enemy(int32_t a, int32_t b) const override;
    bool is_ally(int32_t a, int32_t b) const override;
    float population_used(int32_t player) const override;
    float population_cap(int32_t player) const override;
    bool fleet_cohesion(uint8_t player) const override;
    uint32_t frame() const override;
    bool finished() const override;
    bool end_hold_active() const override;
    uint32_t end_hold_frames_left() const override;
    int32_t retreat_refusal(int32_t player) const override;
    int32_t retreating_player() const override;
    float retreat_seconds_left() const override;
    int32_t control_point_timer() const override;
    int32_t control_point_leader() const override;
    ObjectId lead_object() const override;
    ObjectId galactic_unit(ObjectId id) const override;
    std::span<const presentation::StationUpgrade> station_upgrades() const override;
    bool engine_moving(float speed) const override;

    const terrain::MapData& map() const override;
    uint32_t terrain_type() const override;
    uint32_t environment_index() const override;
    const tactical::combat::WeatherData* weather_data() const override;
    Vec3 start_look_at(const TacticalMode& mode, int32_t player) const override;
    int32_t world_clip_type(ObjectId id) const override;
    bool bombing_run_in_progress(int32_t player) const override;
    bool bombing_run_camera(int32_t player, presentation::BombingRunCamera& out) const override;
    bool fog_type_hidden(int32_t player, objects::TypeIndex type, int32_t owner, const Vec3& position, bool force) const override;
    bool fog_setup_phase() const override;
    const tactical::fog::FogGrid* fog_grid(int32_t player) const override;

    bool can_garrison(ObjectId unit, ObjectId holder) const override;
    bool sw_can_target(const TacticalMode& mode, ObjectId weapon, ObjectId target) const override;
    bool tsw_planet_ok() const override;
    LandDropShape land_drop_shape(uint32_t company_type) const override;
    float player_drop_yaw(int32_t player) const override;
    float space_drop_facing_deg(int32_t player) const override;
    bool setup_drop_clear(const TacticalMode& mode, ObjectId unit, float x, float y) const override;
    bool reinforce_point_ok(const TacticalMode& mode, int32_t player, ObjectId galactic_id, float x, float y) const override;
    bool use_reinforcement_points() const override;
    std::vector<LandDropRadiusObject> land_drop_radius_objects(const objects::ObjectStore& st, int32_t player) const override;
    bool land_drop_blocker(const objects::ObjectStore& st, objects::ObjectHandle h, bool human, DropBox& out) const override;
    void drop_half_extents(uint32_t type, float& hx, float& hy) const override;

    // Live diagnostics for the smoke script and headless traces.
    const BattleStats& stats() const;
    bool combat_alive(ObjectId id) const;
    uint64_t combat_shots() const;
    std::optional<Victory> victory() const override;
    const galactic::BattleRequest* battle_request() const override;
    bool land_raid() const override;
    const BattleRecords* tick_records() const override;
    std::optional<int32_t> sell_refund(const objects::ObjectStore& store, uint8_t player, ObjectId id) const override;
    std::vector<FleetGroups::LockedMove> fleet_move_preview(const TacticalMode& mode, uint8_t player,
                                                    std::span<const ObjectId> units, float x, float y, float facing) const override;

    std::vector<IconLink> icon_links() const override;
    UnitHudStatus unit_hud_status(ObjectId id) const override;
    bool unit_bribed(ObjectId id) const override;
    bool can_attack(ObjectId id) const override;
    bool has_movement(ObjectId id) const override;
    tactical::movement::UnitView movement_view(ObjectId id) const override;
    float movement_speed(ObjectId id) const override;
    std::span<const tactical::movement::V2> land_path(ObjectId id) const override;
    std::span<const tactical::movement::SpaceWaypoint> space_path(ObjectId id) const override;
#ifdef ALAMO_DEV_TOOLS
    ActiveOrders active_orders(ObjectId unit) const override;
#endif
    std::vector<QueuedOrder> queued_orders(ObjectId unit) const override;
    std::optional<tactical::abilities::AbilityDisplay> ability_display(ObjectId id, uint8_t type) const override;
    float bribe_cost(std::span<const uint32_t> users, ObjectId target) const override;
    const tactical::abilities::SpecialAbilityDesc* spent_flame(ObjectId id) const override;
    void sidebar_feed(int32_t player, SidebarFeed& out) const override;
    float garrison_respawn(int32_t player) const override;
    std::vector<Reserve> reserves(int32_t player) const override;
    commands::RejectReason reinforce_block(int32_t player, ObjectId galactic_id) const override;
    bool fleet_groups_enabled() const override;
    std::span<const FleetGroup> fleet_groups() const override;
    const FleetGroup* fleet_group(uint16_t id) const override;

    bool production_enabled() const override;
    std::vector<BuildOptionInfo> station_build_options(const objects::ObjectStore& st, int32_t player,
                                                       ObjectId builder) const override;
    std::span<const tactical::hangar::BuildOrder> production_queue(int32_t player) const override;
    int32_t tactical_price(objects::TypeIndex type) const override;
    bool bombing_run_available(int32_t player) const override;
    float bombing_run_cooldown_fraction(int32_t player) const override;
    bool bombardment_shown(int32_t player) const override;
    bool bombardment_available(int32_t player) const override;
    float bombardment_recharge(int32_t player) const override;
    bool special_weapons_allowed(int32_t player) const override;
    bool bombing_run_target_valid(int32_t player, ::alamo::Vec3 target) const override;
    bool bombardment_target_valid(int32_t player, ::alamo::Vec3 target) const override;
    objects::TypeIndex bombing_run_bomber_type(int32_t player) const override;
    objects::TypeIndex bombardment_ship_type(int32_t player) const override;
    ObjectId first_tsw() const override;
    int32_t tsw_state(ObjectId tsw) const override;
    int32_t retreat_block(int32_t player) const override;
    bool retreat_cancellable(int32_t player) const override;
    float retreat_allowed_progress(int32_t player) const override;
    float retreat_countdown_progress() const override;
    // #811
    bool is_space() const override;
    ObjectId contained_by(ObjectId id) const override;
    bool has_combat_unit(ObjectId id) const override;
    size_t combat_unit_count() const override;
    ObjectId combat_unit_at(size_t index) const override;
    int32_t combat_owner(ObjectId id) const override;
    uint32_t combat_flags(ObjectId id) const override;
    uint32_t combat_desc_index(ObjectId id) const override;
    const tactical::combat::CombatData& combat_data() const override;
    tactical::Vec3 combat_position(ObjectId id) const override;
    tactical::Vec3 combat_facing(ObjectId id) const override;
    float health(ObjectId id) const override;
    float max_health(ObjectId id) const override;
    float shield_fraction(ObjectId id) const override;
    bool base_shield_on(ObjectId id) const override;
    float target_radius(ObjectId id) const override;
    ObjectId current_target(ObjectId id) const override;
    tactical::combat::CanHit can_hit(ObjectId attacker, ObjectId target) const override;
    bool can_repair_hardpoints(ObjectId id) const override;
    float station_weapon_readiness(ObjectId station) const override;
    uint8_t fire_at_position_state(ObjectId id) const override;
    uint32_t hardpoint_count(ObjectId id) const override;
    ObjectId hardpoint_target(ObjectId id, uint32_t hp) const override;
    bool hardpoint_destroyed(ObjectId id, uint32_t hp) const override;
    bool hardpoint_targetable(ObjectId id, uint32_t hp) const override;
    bool hardpoint_disabled(ObjectId id, uint32_t hp) const override;
    tactical::combat::HardpointKind hardpoint_kind(ObjectId id, uint32_t hp) const override;
    float hardpoint_max(ObjectId id, uint32_t hp) const override;
    float hardpoint_health(ObjectId id, uint32_t hp) const override;
    bool hardpoint_repaired_by(ObjectId id, uint32_t hp, int32_t player) const override;
    bool hardpoint_world(ObjectId id, int32_t hp, tactical::Vec3& out) const override;
    uint32_t live_hardpoints(ObjectId id, tactical::combat::HardpointKind kind) const override;
    std::span<const tactical::combat::DeathEvent> deaths() const override;
    std::span<const tactical::combat::DamageEvent> damage_events() const override;
    std::span<const tactical::combat::HitEvent> hit_events() const override;
    std::span<const tactical::combat::ShotEvent> shot_events() const override;
    std::string_view hardpoint_fire_sfx(int32_t hardpoint) const override;
    std::span<const tactical::combat::ObjectId> cough_events() const override;
    std::span<const tactical::combat::HardpointEvent> hardpoint_events() const override;
    std::span<const tactical::combat::CombatSystem::BaseShieldSetState> base_shield_set_states() const override;
    size_t projectile_count() const override;
    tactical::combat::ProjectileView projectile(size_t index) const override;
    std::vector<ObjectId> movement_unit_ids() const override;
    bool team_slot(ObjectId member, ObjectId& container, tactical::movement::V2& slot) const override;
    const tactical::movement::PassabilityGrid& passability() const override;
    uint32_t movement_mask(ObjectId id) const override;
    bool hyperspace_departing(ObjectId id) const override;
    ObjectId container_of(ObjectId member) const override;
    std::span<const ObjectId> members_of(ObjectId container) const override;
    bool ability_active(ObjectId id, uint8_t ability) const override;
    bool has_ability(ObjectId id, uint8_t ability) const override;
    bool ability_autofire(ObjectId id, uint8_t ability) const override;
    const tactical::abilities::SpecialAbilityDesc* special_desc(uint32_t index) const override;
    ObjectId special_target(ObjectId id, uint32_t ability_name_crc) const override;
    bool is_stealthed(ObjectId id, uint32_t frame) const override;
    bool weather_affected(int32_t player) const override;
    bool gravity_field_on(ObjectId generator) const override;
    std::span<const tactical::abilities::AbilityActivation> ability_activations() const override;
    std::span<const tactical::abilities::AbilityEvent> ability_events() const override;
    uint8_t special_weapon_kinds(ObjectId id) const override;
    float special_weapon_readiness(ObjectId id, uint32_t frame) const override;
    float tsw_eta_seconds(ObjectId tsw, tactical::Vec3 position) const override;
    const FleetGroup* fleet_group_of(ObjectId id) const override;
    uint16_t fleet_reserve_assignment(uint32_t reserve) const override;
    std::span<const tactical::combat::HeroClashManager::Clash> hero_clashes() const override;
    std::span<const tactical::combat::HeroClashManager::ActionClash> hero_action_clashes() const override;
    std::span<const tactical::combat::HeroClashManager::EndEvent> hero_clash_ends() const override;
    std::span<const tactical::combat::HeroClashManager::LineEvent> hero_clash_lines() const override;
    const tactical::combat::HeroClashData* hero_clash_data() const override;
    bool weather_active() const override;
    tactical::combat::WeatherType weather_type() const override;
    float weather_intensity() const override;
    float weather_lightning() const override;
    float weather_fog_alpha() const override;
    std::span<const tactical::abilities::SpaceField> space_fields() const override;
    uint32_t field_kinds_at(float x, float y) const override;
    bool capture_points_enabled() const override;
    size_t capture_point_count() const override;
    ObjectId capture_point_at(size_t index) const override;
    int32_t capture_owner(ObjectId point) const override;
    int32_t capture_pending(ObjectId point) const override;
    float capture_progress(ObjectId point) const override;
    ObjectLook object_look(ObjectId id) const override;
    void weakness_marks(std::vector<ObjectId>& out) const override;
    std::string_view ability_particle(ObjectId id, uint8_t type) const override;
    bool turret_pose(ObjectId id, uint32_t hp, float& pitch, float& yaw) const override;
    void beam_inputs(ObjectId id, std::vector<BeamInput>& out) const override;
    uint32_t zap_source(ObjectId id) const override;
    JammerLook jammer(ObjectId id) const override;
    VisualEvents visual_events() const override;
    void applied_specials(ObjectId id, std::vector<tactical::abilities::AppliedSpecialView>& out) const override;
    EffectLook effect_look(ObjectId id, std::vector<tactical::abilities::AppliedSpecialView>& applied) const override;
    ObjectId special_actor(ObjectId id, uint32_t special) const override;
    std::span<const AttachedEffect> attached_effects() const override;
    int32_t engines_online(ObjectId id) const override;
    uint32_t engine_reenable_frame(ObjectId id) const override;
    std::string_view locomotor_token(uint32_t type) const override;
    bool unit_attitude(ObjectId id, float& roll_rad, float& pitch_rad) const override;
    bool map_placement_pose(ObjectId id, MapPlacementPose& out) const override;
    float holster_draw(ObjectId id) const override;
    bool has_fog() const override;
    tactical::fog::FogRenderView fog_render_view(int32_t player) const override;
    bool fog_allied(int32_t player, int32_t owner) const override;
    bool fog_object_hidden(int32_t player, ObjectId id, bool force) const override;
    bool pad_hidden(int32_t player, ObjectId id) const override;
    bool fog_reinforce_overlay(int32_t player, std::vector<uint8_t>& out) const override;
    bool fog_reinforce_source(int32_t player, tactical::fog::ReinforceOverlaySource& out) const override;

private:
    const tactical::abilities::UnitAbilityRecord* ability_record(ObjectId id, uint8_t ability) const override;
    const TacticalBattle* b_;
};

inline std::optional<LiveBattleReadView> live_battle_view(const TacticalBattle* battle) {
    if (!battle) return std::nullopt;
    return LiveBattleReadView(*battle);
}

}  // namespace alamo::sim
