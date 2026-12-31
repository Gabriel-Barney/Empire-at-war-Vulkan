// #810: LiveBattleReadView, the battle read view over a running TacticalBattle. Each query forwards to one const read.
#include "alamo/sim/battle_read_view.hpp"

#include <algorithm>

#include "alamo/sim/battle_tables.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

bool LiveBattleReadView::is_enemy(int32_t a, int32_t b) const { return b_->combat().is_enemy(a, b); }
bool LiveBattleReadView::is_ally(int32_t a, int32_t b) const { return a == b || b_->combat().relation(a, b) == 0; }
float LiveBattleReadView::population_used(int32_t player) const { return b_->population_used(player); }
float LiveBattleReadView::population_cap(int32_t player) const { return b_->population_cap(player); }
bool LiveBattleReadView::fleet_cohesion(uint8_t player) const { return b_->fleet_cohesion(player); }
std::optional<BattleReadView::Victory> LiveBattleReadView::victory() const {
    if (!b_->victory_declared()) return std::nullopt;
    return Victory{b_->victory_declared_player(), b_->victory_declared_type(), b_->victory_declared_silent()};
}
const galactic::BattleRequest* LiveBattleReadView::battle_request() const {
    return &b_->request();
}
bool LiveBattleReadView::land_raid() const {
    return b_->land_raid();
}
const BattleRecords* LiveBattleReadView::tick_records() const {
    return &b_->records();
}
std::optional<int32_t> LiveBattleReadView::sell_refund(const objects::ObjectStore& store, uint8_t player, ObjectId id) const {
    return b_->sell_refund(store, player, id);
}
std::vector<FleetGroups::LockedMove> LiveBattleReadView::fleet_move_preview(const TacticalMode& mode, uint8_t player,
                                                                           std::span<const ObjectId> units, float x, float y, float facing) const {
    return b_->fleet_move_preview(mode, player, units, x, y, facing);
}
uint32_t LiveBattleReadView::frame() const { return b_->frame(); }
const BattleStats& LiveBattleReadView::stats() const { return b_->stats(); }
bool LiveBattleReadView::combat_alive(ObjectId id) const { return b_->combat().alive(id); }
uint64_t LiveBattleReadView::combat_shots() const { return b_->combat().stats().shots; }
bool LiveBattleReadView::finished() const { return b_->finished(); }
bool LiveBattleReadView::end_hold_active() const { return b_->end_hold_active(); }
uint32_t LiveBattleReadView::end_hold_frames_left() const { return b_->end_hold_frames_left(); }
int32_t LiveBattleReadView::retreat_refusal(int32_t player) const { return b_->retreat_refusal(player); }
int32_t LiveBattleReadView::retreating_player() const { return b_->retreating_player(); }
float LiveBattleReadView::retreat_seconds_left() const { return b_->retreat_seconds_left(); }
int32_t LiveBattleReadView::control_point_timer() const { return b_->control_point_timer(); }
int32_t LiveBattleReadView::control_point_leader() const { return b_->control_point_leader(); }
objects::ObjectId LiveBattleReadView::lead_object() const { return b_->lead_object(); }
objects::ObjectId LiveBattleReadView::galactic_unit(ObjectId id) const {
    const auto units = b_->units();
    const auto it = std::lower_bound(units.begin(), units.end(), id,
                                     [](const TacticalBattle::Unit& u, ObjectId key) { return u.id < key; });
    const auto participants = b_->participants();
    if (it == units.end() || it->id != id || it->participant >= participants.size()) return objects::kNoObjectId;
    const auto& part = participants[it->participant];
    return part.built || part.map ? objects::kNoObjectId : part.galactic_id;
}
std::span<const presentation::StationUpgrade> LiveBattleReadView::station_upgrades() const { return b_->station_upgrades(); }
bool LiveBattleReadView::engine_moving(float speed) const { return b_->engine_moving(speed); }

const terrain::MapData& LiveBattleReadView::map() const { return b_->map(); }
uint32_t LiveBattleReadView::terrain_type() const { return b_->terrain_type(); }
uint32_t LiveBattleReadView::environment_index() const { return b_->environment_index(); }
const tactical::combat::WeatherData* LiveBattleReadView::weather_data() const { return b_->weather_data(); }
Vec3 LiveBattleReadView::start_look_at(const TacticalMode& mode, int32_t player) const { return b_->start_look_at(mode, player); }
int32_t LiveBattleReadView::world_clip_type(ObjectId id) const { return b_->world_clip_type(id); }
bool LiveBattleReadView::bombing_run_in_progress(int32_t player) const { return b_->bombing_run_in_progress(player); }
bool LiveBattleReadView::bombing_run_camera(int32_t player, presentation::BombingRunCamera& out) const {
    return b_->bombing_run_camera(player, out);
}
bool LiveBattleReadView::fog_type_hidden(int32_t player, objects::TypeIndex type, int32_t owner, const Vec3& position, bool force) const {
    return b_->fog_type_hidden(player, type, owner, position, force);
}
bool LiveBattleReadView::fog_setup_phase() const { return b_->fog_setup_phase(); }
const tactical::fog::FogGrid* LiveBattleReadView::fog_grid(int32_t player) const { return b_->fog() ? b_->fog()->grid(player) : nullptr; }

bool LiveBattleReadView::can_garrison(ObjectId unit, ObjectId holder) const { return b_->can_garrison(unit, holder); }
bool LiveBattleReadView::sw_can_target(const TacticalMode& mode, ObjectId weapon, ObjectId target) const {
    return b_->sw_can_target(mode, weapon, target);
}
bool LiveBattleReadView::tsw_planet_ok() const { return b_->tsw_planet_ok(); }
LandDropShape LiveBattleReadView::land_drop_shape(uint32_t company_type) const { return b_->land_drop_shape(company_type); }
float LiveBattleReadView::player_drop_yaw(int32_t player) const { return b_->player_drop_yaw(player); }
float LiveBattleReadView::space_drop_facing_deg(int32_t player) const { return b_->space_drop_facing_deg(player); }
bool LiveBattleReadView::setup_drop_clear(const TacticalMode& mode, ObjectId unit, float x, float y) const {
    return b_->setup_drop_clear(mode, unit, x, y);
}
bool LiveBattleReadView::reinforce_point_ok(const TacticalMode& mode, int32_t player, ObjectId galactic_id, float x, float y) const {
    return b_->reinforce_point_ok(mode, player, galactic_id, x, y);
}
bool LiveBattleReadView::use_reinforcement_points() const { return b_->use_reinforcement_points(); }
std::vector<LandDropRadiusObject> BattleReadView::land_drop_radius_objects(const objects::ObjectStore&, int32_t) const {
    return {};
}
std::vector<LandDropRadiusObject> LiveBattleReadView::land_drop_radius_objects(const objects::ObjectStore& st, int32_t player) const {
    return b_->land_drop_radius_objects(st, player);
}
bool LiveBattleReadView::land_drop_blocker(const objects::ObjectStore& st, objects::ObjectHandle h, bool human, DropBox& out) const {
    return b_->land_drop_blocker(st, h, human, out);
}
void LiveBattleReadView::drop_half_extents(uint32_t type, float& hx, float& hy) const {
    b_->drop_half_extents(type, hx, hy);
}

std::vector<BattleReadView::IconLink> LiveBattleReadView::icon_links() const { return b_->icon_links(); }
BattleReadView::UnitHudStatus LiveBattleReadView::unit_hud_status(ObjectId id) const { return b_->unit_hud_status(id); }
bool LiveBattleReadView::unit_bribed(ObjectId id) const { return b_->unit_bribed(id); }
bool LiveBattleReadView::can_attack(ObjectId id) const { return b_->combat().can_attack(static_cast<tactical::combat::ObjectId>(id)); }
bool LiveBattleReadView::has_movement(ObjectId id) const { return b_->movement().has_unit(id); }
tactical::movement::UnitView LiveBattleReadView::movement_view(ObjectId id) const { return b_->movement().view(id); }
float LiveBattleReadView::movement_speed(ObjectId id) const { return b_->movement().speed_of(id); }
std::span<const tactical::movement::V2> LiveBattleReadView::land_path(ObjectId id) const { return b_->movement().land_path(id); }
std::span<const tactical::movement::SpaceWaypoint> LiveBattleReadView::space_path(ObjectId id) const {
    return b_->movement().space_path(id);
}
#ifdef ALAMO_DEV_TOOLS
BattleReadView::ActiveOrders LiveBattleReadView::active_orders(ObjectId unit) const {
    return {b_->combat().ordered_target(unit), b_->combat().ordered_hardpoint(unit),
            b_->abilities().pending_type(unit), b_->abilities().pending_target(unit)};
}
#endif
std::vector<BattleReadView::QueuedOrder> LiveBattleReadView::queued_orders(ObjectId unit) const { return b_->queued_orders(unit); }
float LiveBattleReadView::bribe_cost(std::span<const uint32_t> users, ObjectId target) const {
    const std::vector<tactical::abilities::ObjectId> ids(users.begin(), users.end());
    return b_->abilities().targeting_bribe_cost(ids, tactical::abilities::kTacticalBribe, target, frame());
}
std::string_view LiveBattleReadView::spent_flame_emitter(ObjectId id) const {
    return b_->abilities().spent_flame_emitter(id);
}
std::optional<tactical::abilities::AbilityDisplay> LiveBattleReadView::ability_display(ObjectId id, uint8_t type) const {
    return tactical::abilities::ability_display(b_->abilities(), id, type, frame());
}
std::optional<BattleReadView::AbilityRadii> BattleReadView::ability_radii(ObjectId id, uint8_t type) const {
    const auto* r = ability_record(id, type);
    if (!r) return std::nullopt;
    return AbilityRadii{r->effective_radius, r->area_effect_decal_distance};
}
bool BattleReadView::can_enable_autofire(ObjectId id, uint8_t type) const {
    if (!has_ability(id, type) || ability_autofire(id, type)) return false;
    const auto* r = ability_record(id, type);
    return r && r->supports_autofire;
}
BattleReadView::ObjectId BattleReadView::ability_target(ObjectId id, uint8_t type) const {
    const auto* r = ability_record(id, type);
    return r ? special_target(id, r->gui_name_crc) : objects::kNoObjectId;
}

void LiveBattleReadView::sidebar_feed(int32_t player, SidebarFeed& out) const { b_->sidebar_feed(player, out); }
float LiveBattleReadView::garrison_respawn(int32_t player) const { return b_->garrison_respawn(player); }

std::vector<BattleReadView::Reserve> LiveBattleReadView::reserves(int32_t player) const { return b_->reserves(player); }
commands::RejectReason LiveBattleReadView::reinforce_block(int32_t player, ObjectId galactic_id) const {
    return b_->reinforce_block(player, galactic_id);
}
bool LiveBattleReadView::fleet_groups_enabled() const { return b_->fleet_groups_enabled(); }
std::span<const FleetGroup> LiveBattleReadView::fleet_groups() const { return b_->fleet_groups().groups(); }
const FleetGroup* LiveBattleReadView::fleet_group(uint16_t id) const { return b_->fleet_groups().group(id); }

bool LiveBattleReadView::production_enabled() const { return b_->production_enabled(); }
std::vector<BattleReadView::BuildOptionInfo> LiveBattleReadView::station_build_options(const objects::ObjectStore& st, int32_t player,
                                                                                     ObjectId builder) const {
    return b_->station_build_options(st, player, builder);
}
std::span<const tactical::hangar::BuildOrder> LiveBattleReadView::production_queue(int32_t player) const {
    if (!b_->production_enabled()) return {};
    return b_->production()->queue(player);
}
int32_t LiveBattleReadView::tactical_price(objects::TypeIndex type) const { return b_->tactical_price(type); }

bool LiveBattleReadView::bombing_run_available(int32_t player) const { return b_->bombing_run_available(player); }
float LiveBattleReadView::bombing_run_cooldown_fraction(int32_t player) const { return b_->bombing_run_cooldown_fraction(player); }
bool LiveBattleReadView::bombardment_shown(int32_t player) const { return b_->bombardment_shown(player); }
bool LiveBattleReadView::bombardment_available(int32_t player) const { return b_->bombardment_available(player); }
float LiveBattleReadView::bombardment_recharge(int32_t player) const { return b_->bombardment_recharge(player); }
bool LiveBattleReadView::special_weapons_allowed(int32_t player) const { return b_->special_weapons_allowed(player); }
bool LiveBattleReadView::bombing_run_target_valid(int32_t player, ::alamo::Vec3 target) const {
    return b_->bombing_run_target_valid(player, target);
}
bool LiveBattleReadView::bombardment_target_valid(int32_t player, ::alamo::Vec3 target) const {
    return b_->bombardment_target_valid(player, target);
}
objects::TypeIndex LiveBattleReadView::bombing_run_bomber_type(int32_t player) const { return b_->bombing_run_bomber_type(player); }
objects::TypeIndex LiveBattleReadView::bombardment_ship_type(int32_t player) const { return b_->bombardment_ship_type(player); }
objects::ObjectId LiveBattleReadView::first_tsw() const { return b_->special_weapons().first_tsw(); }
int32_t LiveBattleReadView::tsw_state(ObjectId tsw) const { return b_->tsw_state(tsw); }

int32_t LiveBattleReadView::retreat_block(int32_t player) const { return b_->retreat_block(player); }
bool LiveBattleReadView::retreat_cancellable(int32_t player) const { return b_->retreat_cancellable(player); }
float LiveBattleReadView::retreat_allowed_progress(int32_t player) const { return b_->retreat_allowed_progress(player); }
float LiveBattleReadView::retreat_countdown_progress() const { return b_->retreat_countdown_progress(); }

// #811: the game host's remaining reads.
bool LiveBattleReadView::is_space() const { return b_->is_space(); }
objects::ObjectId LiveBattleReadView::contained_by(ObjectId id) const { return b_->contained_by(id); }

bool LiveBattleReadView::has_combat_unit(ObjectId id) const { return b_->combat().has_unit(id); }
size_t LiveBattleReadView::combat_unit_count() const { return b_->combat().unit_count(); }
objects::ObjectId LiveBattleReadView::combat_unit_at(size_t index) const { return b_->combat().unit_id_at(index); }
int32_t LiveBattleReadView::combat_owner(ObjectId id) const { return b_->combat().owner(id); }
uint32_t LiveBattleReadView::combat_flags(ObjectId id) const { return b_->combat().flags(id); }
uint32_t LiveBattleReadView::combat_desc_index(ObjectId id) const { return b_->combat().desc_index(id); }
const tactical::combat::CombatData& LiveBattleReadView::combat_data() const { return b_->combat().data(); }
tactical::Vec3 LiveBattleReadView::combat_position(ObjectId id) const { return b_->combat().position(id); }
tactical::Vec3 LiveBattleReadView::combat_facing(ObjectId id) const { return b_->combat().facing(id); }
float LiveBattleReadView::health(ObjectId id) const { return b_->combat().health(id); }
float LiveBattleReadView::max_health(ObjectId id) const { return b_->combat().max_health(id); }
float LiveBattleReadView::shield_fraction(ObjectId id) const { return b_->combat().shield_fraction(id); }
bool LiveBattleReadView::base_shield_on(ObjectId id) const {
    return b_->combat().has_unit(id) && b_->combat().base_shield_active(id);
}
float LiveBattleReadView::target_radius(ObjectId id) const { return b_->combat().target_radius(id); }
objects::ObjectId LiveBattleReadView::current_target(ObjectId id) const { return b_->combat().current_target(id); }
tactical::combat::CanHit LiveBattleReadView::can_hit(ObjectId attacker, ObjectId target) const { return b_->combat().can_hit(attacker, target); }
bool LiveBattleReadView::can_repair_hardpoints(ObjectId id) const { return b_->combat().can_repair_hardpoints(id); }
float LiveBattleReadView::station_weapon_readiness(ObjectId station) const { return b_->combat().special_weapon_readiness(station); }
uint8_t LiveBattleReadView::fire_at_position_state(ObjectId id) const { return b_->combat().fire_at_position_state(id); }
uint32_t LiveBattleReadView::hardpoint_count(ObjectId id) const { return b_->combat().hardpoint_count(id); }
objects::ObjectId LiveBattleReadView::hardpoint_target(ObjectId id, uint32_t hp) const { return b_->combat().hardpoint_target(id, hp); }
bool LiveBattleReadView::hardpoint_destroyed(ObjectId id, uint32_t hp) const { return b_->combat().hardpoint_destroyed(id, hp); }
bool LiveBattleReadView::hardpoint_targetable(ObjectId id, uint32_t hp) const { return b_->combat().hardpoint_targetable(id, hp); }
bool LiveBattleReadView::hardpoint_disabled(ObjectId id, uint32_t hp) const { return b_->combat().hardpoint_disabled(id, hp); }
tactical::combat::HardpointKind LiveBattleReadView::hardpoint_kind(ObjectId id, uint32_t hp) const { return b_->combat().hardpoint_kind(id, hp); }
float LiveBattleReadView::hardpoint_max(ObjectId id, uint32_t hp) const { return b_->combat().hardpoint_max(id, hp); }
float LiveBattleReadView::hardpoint_health(ObjectId id, uint32_t hp) const { return b_->combat().hardpoint_health(id, hp); }
bool LiveBattleReadView::hardpoint_repaired_by(ObjectId id, uint32_t hp, int32_t player) const {
    return b_->combat().hardpoint_repaired_by(id, hp, player);
}
bool LiveBattleReadView::hardpoint_world(ObjectId id, int32_t hp, tactical::Vec3& out) const { return b_->combat().hardpoint_world(id, hp, out); }
uint32_t LiveBattleReadView::live_hardpoints(ObjectId id, tactical::combat::HardpointKind kind) const {
    return b_->combat().live_hardpoints(id, kind);
}
std::span<const tactical::combat::DeathEvent> LiveBattleReadView::deaths() const { return b_->combat().deaths(); }
std::span<const tactical::combat::DamageEvent> LiveBattleReadView::damage_events() const { return b_->combat().damage_events(); }
std::span<const tactical::combat::HitEvent> LiveBattleReadView::hit_events() const { return b_->combat().hit_events(); }
std::string_view LiveBattleReadView::hardpoint_fire_sfx(int32_t hardpoint) const {
    const auto& effects = b_->tables().hardpoint_effects;
    if (hardpoint < 0 || static_cast<size_t>(hardpoint) >= effects.size()) return {};
    return effects[static_cast<size_t>(hardpoint)].fire_sfx;
}

std::span<const tactical::combat::ShotEvent> LiveBattleReadView::shot_events() const { return b_->combat().shot_events(); }
std::span<const tactical::combat::ObjectId> LiveBattleReadView::cough_events() const { return b_->combat().cough_events(); }
std::span<const tactical::combat::HardpointEvent> LiveBattleReadView::hardpoint_events() const { return b_->combat().hardpoint_events(); }
std::span<const tactical::combat::BaseShieldSetState> LiveBattleReadView::base_shield_set_states() const {
    return b_->combat().base_shield_set_states();
}
size_t LiveBattleReadView::projectile_count() const { return b_->combat().projectile_count(); }
tactical::combat::ProjectileView LiveBattleReadView::projectile(size_t index) const { return b_->combat().projectile(index); }

std::vector<objects::ObjectId> LiveBattleReadView::movement_unit_ids() const { return b_->movement().unit_ids(); }
bool LiveBattleReadView::team_slot(ObjectId member, ObjectId& container, tactical::movement::V2& slot) const {
    return b_->movement().team_slot(member, container, slot);
}
const tactical::movement::PassabilityGrid& LiveBattleReadView::passability() const { return b_->movement().grid(); }
uint32_t LiveBattleReadView::movement_mask(ObjectId id) const { return b_->movement().mask_of(id); }
bool LiveBattleReadView::hyperspace_departing(ObjectId id) const { return b_->hyperspace().departing(id); }

objects::ObjectId LiveBattleReadView::container_of(ObjectId member) const { return b_->abilities().container_of(member); }
std::span<const objects::ObjectId> LiveBattleReadView::members_of(ObjectId container) const { return b_->abilities().members_of(container); }
bool LiveBattleReadView::ability_active(ObjectId id, uint8_t ability) const { return b_->abilities().is_active(id, ability); }
bool LiveBattleReadView::has_ability(ObjectId id, uint8_t ability) const { return b_->abilities().has_ability(id, ability); }
bool LiveBattleReadView::ability_autofire(ObjectId id, uint8_t ability) const { return b_->abilities().is_autofire(id, ability); }
const tactical::abilities::UnitAbilityRecord* LiveBattleReadView::ability_record(ObjectId id, uint8_t ability) const {
    return b_->abilities().record(id, ability);
}
const tactical::abilities::SpecialAbilityDesc* LiveBattleReadView::special_desc(uint32_t index) const { return b_->abilities().special_desc(index); }
objects::ObjectId LiveBattleReadView::special_target(ObjectId id, uint32_t ability_name_crc) const {
    return b_->abilities().special_target(id, ability_name_crc);
}
bool LiveBattleReadView::is_stealthed(ObjectId id, uint32_t frame) const { return b_->abilities().is_stealthed(id, frame); }
bool LiveBattleReadView::weather_affected(int32_t player) const { return b_->abilities().weather_affected(player); }
bool LiveBattleReadView::gravity_field_on(ObjectId generator) const { return b_->abilities().gravity_field_on(generator); }
std::span<const tactical::abilities::AbilityActivation> LiveBattleReadView::ability_activations() const {
    return b_->abilities().activation_events();
}
std::span<const tactical::abilities::AbilityEvent> LiveBattleReadView::ability_events() const { return b_->abilities().events(); }

uint8_t LiveBattleReadView::special_weapon_kinds(ObjectId id) const { return b_->special_weapons().kinds(id); }
float LiveBattleReadView::special_weapon_readiness(ObjectId id, uint32_t frame) const { return b_->special_weapons().readiness(id, frame); }
float LiveBattleReadView::tsw_eta_seconds(ObjectId tsw, tactical::Vec3 position) const {
    return b_->special_weapons().tsw_eta_seconds(tsw, position);
}

const FleetGroup* LiveBattleReadView::fleet_group_of(ObjectId id) const { return b_->fleet_groups().group_of(id); }
uint16_t LiveBattleReadView::fleet_reserve_assignment(uint32_t reserve) const { return b_->fleet_groups().reserve_assignment(reserve); }

std::span<const tactical::combat::HeroClashManager::Clash> LiveBattleReadView::hero_clashes() const { return b_->hero_clashes().clashes(); }
std::span<const tactical::combat::HeroClashManager::ActionClash> LiveBattleReadView::hero_action_clashes() const {
    return b_->hero_clashes().action_clashes();
}
std::span<const tactical::combat::HeroClashManager::EndEvent> LiveBattleReadView::hero_clash_ends() const { return b_->hero_clashes().ended(); }
std::span<const tactical::combat::HeroClashManager::LineEvent> LiveBattleReadView::hero_clash_lines() const {
    return b_->hero_clashes().lines();
}
const tactical::combat::HeroClashData* LiveBattleReadView::hero_clash_data() const { return b_->hero_clashes().data(); }

bool LiveBattleReadView::weather_active() const { return b_->weather().active(); }
tactical::combat::WeatherType LiveBattleReadView::weather_type() const { return b_->weather().type(); }
float LiveBattleReadView::weather_intensity() const { return b_->weather().intensity(); }
float LiveBattleReadView::weather_lightning() const { return b_->weather().lightning(); }
float LiveBattleReadView::weather_fog_alpha() const { return b_->weather().fog_alpha(); }

std::span<const tactical::abilities::SpaceField> LiveBattleReadView::space_fields() const { return b_->space_fields().fields(); }
uint32_t LiveBattleReadView::field_kinds_at(float x, float y) const { return b_->space_fields().kinds_at(x, y); }

bool LiveBattleReadView::capture_points_enabled() const { return b_->captures() != nullptr; }
size_t LiveBattleReadView::capture_point_count() const { return b_->captures() ? b_->captures()->point_count() : 0; }
objects::ObjectId LiveBattleReadView::capture_point_at(size_t index) const { return b_->captures()->point_at(index); }
int32_t LiveBattleReadView::capture_owner(ObjectId point) const { return b_->captures() ? b_->captures()->owner(point) : -1; }
int32_t LiveBattleReadView::capture_pending(ObjectId point) const { return b_->captures() ? b_->captures()->pending(point) : -1; }
float LiveBattleReadView::capture_progress(ObjectId point) const { return b_->captures() ? b_->captures()->progress(point) : 0.0f; }

std::span<const AttachedEffect> LiveBattleReadView::attached_effects() const { return b_->attached_effects(); }
int32_t LiveBattleReadView::engines_online(ObjectId id) const { return b_->engines_online(id); }
uint32_t LiveBattleReadView::engine_reenable_frame(ObjectId id) const { return b_->engines().reenable_frame(id); }
std::string_view LiveBattleReadView::locomotor_token(uint32_t type) const { return b_->locomotor_token(type); }
bool LiveBattleReadView::unit_attitude(ObjectId id, float& roll_rad, float& pitch_rad) const {
    return b_->unit_attitude(id, roll_rad, pitch_rad);
}

bool LiveBattleReadView::map_placement_pose(ObjectId id, MapPlacementPose& out) const {
    return b_->map_placement_pose(id, out);
}
float LiveBattleReadView::holster_draw(ObjectId id) const { return b_->holster_draw(id); }
bool LiveBattleReadView::has_fog() const { return b_->fog() != nullptr; }
tactical::fog::FogRenderView LiveBattleReadView::fog_render_view(int32_t player) const { return b_->fog()->render_view(player); }
bool LiveBattleReadView::fog_allied(int32_t player, int32_t owner) const { return b_->fog()->allied(player, owner); }
bool LiveBattleReadView::pad_hidden(int32_t player, ObjectId id) const { return b_->pad_hidden(player, id); }
bool LiveBattleReadView::fog_object_hidden(int32_t player, ObjectId id, bool force) const {
    return b_->fog_object_hidden(player, id, force);
}
bool LiveBattleReadView::fog_reinforce_overlay(int32_t player, std::vector<uint8_t>& out) const {
    return b_->fog_reinforce_overlay(player, out);
}
bool LiveBattleReadView::fog_reinforce_source(int32_t player, tactical::fog::ReinforceOverlaySource& out) const {
    return b_->fog_reinforce_source(player, out);
}

namespace ab = tactical::abilities;

ObjectLook LiveBattleReadView::object_look(ObjectId id) const {
    auto out = combat_look(b_->combat(), id, frame());
    const auto& a = b_->abilities();
    if (!a.has_object(id)) return out;
    out.bribed = a.bribed(id);
    a.active_ability_bits(id, out.ability_bits);
    out.stealth_applied = a.is_stealthed(id, frame());
    for (const uint8_t type : {ab::kStealth, ab::kForceCloak}) {
        const auto* rec = a.has_ability(id, type) ? a.record(id, type) : nullptr;
        if (!rec) continue;
        if (a.special_applied(id, rec->gui_name_crc)) out.stealth_applied = true;
        else if (a.is_active(id, type)) out.stealth_broken = true;
    }
    return out;
}

void LiveBattleReadView::weakness_marks(std::vector<ObjectId>& out) const { b_->abilities().weakness_marks(out); }

std::string_view LiveBattleReadView::ability_particle(ObjectId id, uint8_t type) const {
    const auto* rec = b_->abilities().record(id, type);
    return rec ? std::string_view(rec->particle_effect) : std::string_view{};
}

bool LiveBattleReadView::turret_pose(ObjectId id, uint32_t hp, float& pitch, float& yaw) const {
    return b_->combat().hardpoint_turret_pose(id, hp, pitch, yaw);
}

void LiveBattleReadView::beam_inputs(ObjectId id, std::vector<BeamInput>& out) const {
    collect_beams(b_->abilities(), b_->combat(), id, out);
}

uint32_t LiveBattleReadView::zap_source(ObjectId id) const { return active_zap(b_->abilities(), id); }

JammerLook LiveBattleReadView::jammer(ObjectId id) const {
    JammerLook out;
    out.jammed = b_->combat().has_unit(id) && b_->combat().is_jammed(id, frame());
    if (b_->abilities().has_object(id)) {
        out.stealthed = b_->abilities().is_stealthed(id, frame());
        out.special = b_->abilities().jamming_special(id, out.radius);
    }
    return out;
}

VisualEvents LiveBattleReadView::visual_events() const {
    const auto& a = b_->abilities();
    const auto& cfg = a.config();
    return {cfg.fps, cfg.earthquake_transition_time, cfg.telekinesis_transition_time, a.visual_events(), b_->combat().stun_visual_events()};
}

void LiveBattleReadView::applied_specials(ObjectId id, std::vector<ab::AppliedSpecialView>& out) const {
    b_->abilities().applied_specials(id, out);
}

EffectLook LiveBattleReadView::effect_look(ObjectId id, std::vector<ab::AppliedSpecialView>& applied) const {
    const auto& a = b_->abilities();
    const auto& combat = b_->combat();
    EffectLook out;
    a.applied_specials(id, applied);
    if (!applied.empty()) {
        out.animation = a.anim_type_at(id, frame());
        out.clip_frame = a.anim_clip_frame(id, frame());
    }
    if (combat.has_unit(id)) {
        out.infected = combat.infection_attached(id) && combat.infection_suspend_count(id) == 0;
        out.contact = combat.base_shield_straddled(id) != tactical::combat::kNoObject &&
                      combat.base_shield_contact(id, out.point, out.normal);
    }
    return out;
}

ObjectId LiveBattleReadView::special_actor(ObjectId id, uint32_t special) const {
    return b_->abilities().special_actor(id, special);
}

}  // namespace alamo::sim
