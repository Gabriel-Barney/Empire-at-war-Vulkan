// #810: StubBattleView, the hand-built adapter of the battle read view (alamo/sim/battle_read_view.hpp) for tests. A
// test sets the public fields to the battle it wants presentation code to see; no campaign, session or TacticalBattle is
// built. Every query answers from these fields; an id the test did not set reads as an absent unit. Header-only; the
// test links the sim library that declares BattleReadView.
#pragma once
#include <map>
#include <vector>

#include "alamo/sim/battle_read_view.hpp"

namespace alamo::test {

class StubBattleView final : public sim::BattleReadView {
public:
    struct Player {
        float population_used = 0.0f;
        float population_cap = -1.0f;
        bool fleet_cohesion = false;
        float garrison_respawn = -1.0f;
        SidebarFeed sidebar;
        std::vector<Reserve> reserves;
        std::vector<tactical::hangar::BuildOrder> production;
        bool bombing_run_available = false;
        float bombing_run_cooldown_fraction = 0.0f;
        bool bombardment_shown = false;
        bool bombardment_available = false;
        float bombardment_recharge = 0.0f;
        bool special_weapons_allowed = false;
        int32_t retreat_block = 1;  // refused
        bool retreat_cancellable = false;
    };
    struct Unit {
        bool can_attack = false;
        bool movable = false;
        tactical::movement::UnitView movement{};
        std::vector<tactical::movement::V2> land_path;
        std::vector<tactical::movement::SpaceWaypoint> space_path;
        std::vector<QueuedOrder> queued;
        UnitHudStatus hud;
        std::vector<BuildOptionInfo> build_options;  // a production builder's options
    };

    std::map<int32_t, Player> players;
    std::map<ObjectId, Unit> units;
    std::vector<std::pair<int32_t, int32_t>> enemies;  // (a, b) pairs, either order
    std::vector<IconLink> icons;                       // ascending unit id
    std::vector<sim::FleetGroup> groups;                    // creation order
    bool groups_on = false;
    struct ReserveGroup {
        uint16_t group = commands::kAssignDefault;
        bool picked = false;  // the player's pick (else the galactic-fleet rule's group)
    };
    std::map<ObjectId, ReserveGroup> reserve_group;  // absent: kAssignDefault, not picked
    std::map<ObjectId, commands::RejectReason> reinforce_refusals;
    bool production_on = false;
    ObjectId tsw = objects::kNoObjectId;
    int32_t tsw_state_value = -1;
    uint32_t frame_value = 0;
    float retreat_allowed = 1.0f;
    float retreat_countdown = -1.0f;

    Player& player(int32_t p) { return players[p]; }
    Unit& unit(ObjectId id) { return units[id]; }

    bool is_enemy(int32_t a, int32_t b) const override {
        for (const auto& [x, y] : enemies)
            if ((x == a && y == b) || (x == b && y == a)) return true;
        return false;
    }
    float population_used(int32_t p) const override { return get(p).population_used; }
    float population_cap(int32_t p) const override { return get(p).population_cap; }
    bool fleet_cohesion(uint8_t p) const override { return get(p).fleet_cohesion; }
    uint32_t frame() const override { return frame_value; }
    std::vector<IconLink> icon_links() const override { return icons; }
    UnitHudStatus unit_hud_status(ObjectId id) const override { return u(id) ? u(id)->hud : UnitHudStatus{}; }
    bool can_attack(ObjectId id) const override { return u(id) && u(id)->can_attack; }
    bool has_movement(ObjectId id) const override { return u(id) && u(id)->movable; }
    tactical::movement::UnitView movement_view(ObjectId id) const override { return u(id) ? u(id)->movement : tactical::movement::UnitView{}; }
    std::span<const tactical::movement::V2> land_path(ObjectId id) const override {
        return u(id) ? std::span<const tactical::movement::V2>(u(id)->land_path) : std::span<const tactical::movement::V2>{};
    }
    std::span<const tactical::movement::SpaceWaypoint> space_path(ObjectId id) const override {
        return u(id) ? std::span<const tactical::movement::SpaceWaypoint>(u(id)->space_path)
                     : std::span<const tactical::movement::SpaceWaypoint>{};
    }
    std::vector<QueuedOrder> queued_orders(ObjectId id) const override { return u(id) ? u(id)->queued : std::vector<QueuedOrder>{}; }
    const tactical::abilities::AbilitySystem* ability_system() const override { return nullptr; }
    void sidebar_feed(int32_t p, SidebarFeed& out) const override { out = get(p).sidebar; }
    float garrison_respawn(int32_t p) const override { return get(p).garrison_respawn; }
    std::vector<Reserve> reserves(int32_t p) const override { return get(p).reserves; }
    commands::RejectReason reinforce_block(int32_t, ObjectId galactic_id) const override {
        const auto it = reinforce_refusals.find(galactic_id);
        return it == reinforce_refusals.end() ? commands::RejectReason::None : it->second;
    }
    bool fleet_groups_enabled() const override { return groups_on; }
    std::span<const sim::FleetGroup> fleet_groups() const override { return groups; }
    const sim::FleetGroup* fleet_group(uint16_t id) const override {
        for (const sim::FleetGroup& g : groups)
            if (g.id == id) return &g;
        return nullptr;
    }
    uint16_t fleet_reserve_group(int32_t, ObjectId reserve, bool& picked) const override {
        const auto it = reserve_group.find(reserve);
        picked = it != reserve_group.end() && it->second.picked;
        return it == reserve_group.end() ? commands::kAssignDefault : it->second.group;
    }
    bool production_enabled() const override { return production_on; }
    std::vector<BuildOptionInfo> station_build_options(const objects::ObjectStore&, int32_t, ObjectId builder) const override {
        return u(builder) ? u(builder)->build_options : std::vector<BuildOptionInfo>{};
    }
    std::span<const tactical::hangar::BuildOrder> production_queue(int32_t p) const override {
        const auto it = players.find(p);
        return it == players.end() ? std::span<const tactical::hangar::BuildOrder>{}
                                   : std::span<const tactical::hangar::BuildOrder>(it->second.production);
    }
    bool bombing_run_available(int32_t p) const override { return get(p).bombing_run_available; }
    float bombing_run_cooldown_fraction(int32_t p) const override { return get(p).bombing_run_cooldown_fraction; }
    bool bombardment_shown(int32_t p) const override { return get(p).bombardment_shown; }
    bool bombardment_available(int32_t p) const override { return get(p).bombardment_available; }
    float bombardment_recharge(int32_t p) const override { return get(p).bombardment_recharge; }
    bool special_weapons_allowed(int32_t p) const override { return get(p).special_weapons_allowed; }
    ObjectId first_tsw() const override { return tsw; }
    int32_t tsw_state(ObjectId id) const override { return id == tsw && tsw != objects::kNoObjectId ? tsw_state_value : -1; }
    int32_t retreat_block(int32_t p) const override { return get(p).retreat_block; }
    bool retreat_cancellable(int32_t p) const override { return get(p).retreat_cancellable; }
    float retreat_allowed_progress() const override { return retreat_allowed; }
    float retreat_countdown_progress() const override { return retreat_countdown; }

private:
    const Player& get(int32_t p) const {
        static const Player none{};
        const auto it = players.find(p);
        return it == players.end() ? none : it->second;
    }
    const Unit* u(ObjectId id) const {
        const auto it = units.find(id);
        return it == units.end() ? nullptr : &it->second;
    }
};

}  // namespace alamo::test
