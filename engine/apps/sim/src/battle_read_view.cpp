// #810: LiveBattleReadView, the battle read view over a running TacticalBattle. Each query forwards to one const read.
#include "alamo/sim/battle_read_view.hpp"

namespace alamo::sim {

bool LiveBattleReadView::is_enemy(int32_t a, int32_t b) const { return b_->combat().is_enemy(a, b); }
float LiveBattleReadView::population_used(int32_t player) const { return b_->population_used(player); }
float LiveBattleReadView::population_cap(int32_t player) const { return b_->population_cap(player); }
bool LiveBattleReadView::fleet_cohesion(uint8_t player) const { return b_->fleet_cohesion(player); }
uint32_t LiveBattleReadView::frame() const { return b_->frame(); }

std::vector<BattleReadView::IconLink> LiveBattleReadView::icon_links() const { return b_->icon_links(); }
BattleReadView::UnitHudStatus LiveBattleReadView::unit_hud_status(ObjectId id) const { return b_->unit_hud_status(id); }
bool LiveBattleReadView::can_attack(ObjectId id) const { return b_->combat().can_attack(static_cast<tactical::combat::ObjectId>(id)); }
bool LiveBattleReadView::has_movement(ObjectId id) const { return b_->movement().has_unit(id); }
tactical::movement::UnitView LiveBattleReadView::movement_view(ObjectId id) const { return b_->movement().view(id); }
std::span<const tactical::movement::V2> LiveBattleReadView::land_path(ObjectId id) const { return b_->movement().land_path(id); }
std::span<const tactical::movement::SpaceWaypoint> LiveBattleReadView::space_path(ObjectId id) const {
    return b_->movement().space_path(id);
}
std::vector<BattleReadView::QueuedOrder> LiveBattleReadView::queued_orders(ObjectId unit) const { return b_->queued_orders(unit); }
const tactical::abilities::AbilitySystem* LiveBattleReadView::ability_system() const { return &b_->abilities(); }

void LiveBattleReadView::sidebar_feed(int32_t player, SidebarFeed& out) const { b_->sidebar_feed(player, out); }
float LiveBattleReadView::garrison_respawn(int32_t player) const { return b_->garrison_respawn(player); }

std::vector<BattleReadView::Reserve> LiveBattleReadView::reserves(int32_t player) const { return b_->reserves(player); }
commands::RejectReason LiveBattleReadView::reinforce_block(int32_t player, ObjectId galactic_id) const {
    return b_->reinforce_block(player, galactic_id);
}
bool LiveBattleReadView::fleet_groups_enabled() const { return b_->fleet_groups_enabled(); }
std::span<const FleetGroup> LiveBattleReadView::fleet_groups() const { return b_->fleet_groups().groups(); }
const FleetGroup* LiveBattleReadView::fleet_group(uint16_t id) const { return b_->fleet_groups().group(id); }
uint16_t LiveBattleReadView::fleet_reserve_group(int32_t player, ObjectId reserve, bool& picked) const {
    return b_->fleet_reserve_group(player, reserve, picked);
}

bool LiveBattleReadView::production_enabled() const { return b_->production_enabled(); }
std::vector<BattleReadView::BuildOptionInfo> LiveBattleReadView::station_build_options(const objects::ObjectStore& st, int32_t player,
                                                                                     ObjectId builder) const {
    return b_->station_build_options(st, player, builder);
}
std::span<const tactical::hangar::BuildOrder> LiveBattleReadView::production_queue(int32_t player) const {
    if (!b_->production_enabled()) return {};
    return b_->production()->queue(player);
}

bool LiveBattleReadView::bombing_run_available(int32_t player) const { return b_->bombing_run_available(player); }
float LiveBattleReadView::bombing_run_cooldown_fraction(int32_t player) const { return b_->bombing_run_cooldown_fraction(player); }
bool LiveBattleReadView::bombardment_shown(int32_t player) const { return b_->bombardment_shown(player); }
bool LiveBattleReadView::bombardment_available(int32_t player) const { return b_->bombardment_available(player); }
float LiveBattleReadView::bombardment_recharge(int32_t player) const { return b_->bombardment_recharge(player); }
bool LiveBattleReadView::special_weapons_allowed(int32_t player) const { return b_->special_weapons_allowed(player); }
objects::ObjectId LiveBattleReadView::first_tsw() const { return b_->special_weapons().first_tsw(); }
int32_t LiveBattleReadView::tsw_state(ObjectId tsw) const { return b_->tsw_state(tsw); }

int32_t LiveBattleReadView::retreat_block(int32_t player) const { return b_->retreat_block(player); }
bool LiveBattleReadView::retreat_cancellable(int32_t player) const { return b_->retreat_cancellable(player); }
float LiveBattleReadView::retreat_allowed_progress() const { return b_->retreat_allowed_progress(); }
float LiveBattleReadView::retreat_countdown_progress() const { return b_->retreat_countdown_progress(); }

}  // namespace alamo::sim
