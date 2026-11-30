// #810 (architecture roadmap #794, phase A2): the battle read view - the one read-only interface presentation code uses
// to look at a battle, instead of TacticalBattle's combat() / movement() / abilities() accessors.
//
//   BattleReadView      const queries only; nothing here changes battle state or is read by the simulation.
//   LiveBattleReadView  the adapter over a running TacticalBattle (one pointer; build one per frame or keep one).
//
// The other adapter is a hand-built view for tests: alamo/test/stub_battle_view.hpp (engine/test_support), so a
// presentation test needs no campaign or session. A query a reader needs is added here, to both adapters, rather than
// reached through a battle subsystem. Presentation reads run between ticks (the battle is not ticking).
#pragma once
#include <cstdint>
#include <span>
#include <vector>

#include "alamo/sim/tactical_battle.hpp"

namespace alamo::sim {

class BattleReadView {
public:
    using ObjectId = objects::ObjectId;
    using IconLink = TacticalBattle::IconLink;
    using UnitHudStatus = TacticalBattle::UnitHudStatus;
    using SidebarFeed = TacticalBattle::SidebarFeed;
    using Reserve = TacticalBattle::Reserve;
    using QueuedOrder = TacticalBattle::QueuedOrder;
    using BuildOptionInfo = TacticalBattle::BuildOptionInfo;

    virtual ~BattleReadView() = default;

    // --- players and diplomacy ---
    virtual bool is_enemy(int32_t a, int32_t b) const = 0;          // CombatSystem::is_enemy (battle diplomacy)
    virtual float population_used(int32_t player) const = 0;
    virtual float population_cap(int32_t player) const = 0;         // < 0: no tactical cap (land)
    virtual bool fleet_cohesion(uint8_t player) const = 0;
    virtual uint32_t frame() const = 0;

    // --- units ---
    virtual std::vector<IconLink> icon_links() const = 0;           // ascending unit id
    virtual UnitHudStatus unit_hud_status(ObjectId id) const = 0;
    virtual bool can_attack(ObjectId id) const = 0;                 // CombatSystem: has a live weapon
    virtual bool has_movement(ObjectId id) const = 0;               // MovementSystem: a movable unit
    virtual tactical::movement::UnitView movement_view(ObjectId id) const = 0;  // has_movement(id) first
    virtual std::span<const tactical::movement::V2> land_path(ObjectId id) const = 0;
    virtual std::span<const tactical::movement::SpaceWaypoint> space_path(ObjectId id) const = 0;
    virtual std::vector<QueuedOrder> queued_orders(ObjectId unit) const = 0;
    // The S9 ability state the ui's ability readers take (ui::abilities_from_s9, overhead_ability_icons). Null: none
    // (a hand-built view without abilities).
    virtual const tactical::abilities::AbilitySystem* ability_system() const = 0;

    // --- sidebar and garrison ---
    virtual void sidebar_feed(int32_t player, SidebarFeed& out) const = 0;
    virtual float garrison_respawn(int32_t player) const = 0;       // -1: no re-delivery timer

    // --- reinforcements and fleet groups ---
    virtual std::vector<Reserve> reserves(int32_t player) const = 0;
    virtual commands::RejectReason reinforce_block(int32_t player, ObjectId galactic_id) const = 0;
    virtual bool fleet_groups_enabled() const = 0;
    virtual std::span<const FleetGroup> fleet_groups() const = 0;  // creation order
    virtual const FleetGroup* fleet_group(uint16_t id) const = 0;   // null: none
    virtual uint16_t fleet_reserve_group(int32_t player, ObjectId reserve, bool& picked) const = 0;

    // --- skirmish production ---
    virtual bool production_enabled() const = 0;
    virtual std::vector<BuildOptionInfo> station_build_options(const objects::ObjectStore& st, int32_t player,
                                                               ObjectId builder) const = 0;
    virtual std::span<const tactical::hangar::BuildOrder> production_queue(int32_t player) const = 0;  // queue order

    // --- special weapons ---
    virtual bool bombing_run_available(int32_t player) const = 0;
    virtual float bombing_run_cooldown_fraction(int32_t player) const = 0;
    virtual bool bombardment_shown(int32_t player) const = 0;
    virtual bool bombardment_available(int32_t player) const = 0;
    virtual float bombardment_recharge(int32_t player) const = 0;
    virtual bool special_weapons_allowed(int32_t player) const = 0;
    virtual ObjectId first_tsw() const = 0;                         // kNoObjectId: none
    virtual int32_t tsw_state(ObjectId tsw) const = 0;              // < 0: not a TSW

    // --- retreat ---
    virtual int32_t retreat_block(int32_t player) const = 0;        // 0: a retreat may start
    virtual bool retreat_cancellable(int32_t player) const = 0;
    virtual float retreat_allowed_progress() const = 0;
    virtual float retreat_countdown_progress() const = 0;           // < 0: no countdown running
};

class LiveBattleReadView final : public BattleReadView {
public:
    explicit LiveBattleReadView(const TacticalBattle& b) : b_(&b) {}
    const TacticalBattle& battle() const { return *b_; }

    bool is_enemy(int32_t a, int32_t b) const override;
    float population_used(int32_t player) const override;
    float population_cap(int32_t player) const override;
    bool fleet_cohesion(uint8_t player) const override;
    uint32_t frame() const override;
    std::vector<IconLink> icon_links() const override;
    UnitHudStatus unit_hud_status(ObjectId id) const override;
    bool can_attack(ObjectId id) const override;
    bool has_movement(ObjectId id) const override;
    tactical::movement::UnitView movement_view(ObjectId id) const override;
    std::span<const tactical::movement::V2> land_path(ObjectId id) const override;
    std::span<const tactical::movement::SpaceWaypoint> space_path(ObjectId id) const override;
    std::vector<QueuedOrder> queued_orders(ObjectId unit) const override;
    const tactical::abilities::AbilitySystem* ability_system() const override;
    void sidebar_feed(int32_t player, SidebarFeed& out) const override;
    float garrison_respawn(int32_t player) const override;
    std::vector<Reserve> reserves(int32_t player) const override;
    commands::RejectReason reinforce_block(int32_t player, ObjectId galactic_id) const override;
    bool fleet_groups_enabled() const override;
    std::span<const FleetGroup> fleet_groups() const override;
    const FleetGroup* fleet_group(uint16_t id) const override;
    uint16_t fleet_reserve_group(int32_t player, ObjectId reserve, bool& picked) const override;
    bool production_enabled() const override;
    std::vector<BuildOptionInfo> station_build_options(const objects::ObjectStore& st, int32_t player,
                                                       ObjectId builder) const override;
    std::span<const tactical::hangar::BuildOrder> production_queue(int32_t player) const override;
    bool bombing_run_available(int32_t player) const override;
    float bombing_run_cooldown_fraction(int32_t player) const override;
    bool bombardment_shown(int32_t player) const override;
    bool bombardment_available(int32_t player) const override;
    float bombardment_recharge(int32_t player) const override;
    bool special_weapons_allowed(int32_t player) const override;
    ObjectId first_tsw() const override;
    int32_t tsw_state(ObjectId tsw) const override;
    int32_t retreat_block(int32_t player) const override;
    bool retreat_cancellable(int32_t player) const override;
    float retreat_allowed_progress() const override;
    float retreat_countdown_progress() const override;

private:
    const TacticalBattle* b_;
};

}  // namespace alamo::sim
