// #810: StubBattleView, the hand-built adapter of the battle read view (alamo/sim/battle_read_view.hpp) for tests. A
// test sets the public fields to the battle it wants presentation code to see; no campaign, session or TacticalBattle is
// built. Every query answers from these fields; an id the test did not set reads as an absent unit. Header-only; the
// test links the sim library that declares BattleReadView.
#pragma once
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/terrain/ted.hpp"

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
        // #1511 the strike picks: a point's validity (unset: every point refused) and the striking types
        std::function<bool(::alamo::Vec3)> bombing_run_target_ok, bombardment_target_ok;
        objects::TypeIndex bomber_type = objects::kNone, bombard_ship_type = objects::kNone;
        int32_t retreat_block = 1;  // refused
        bool retreat_cancellable = false;
        int32_t retreat_refusal = 0;
        float drop_yaw = 0;
        const tactical::fog::FogGrid* fog_grid = nullptr;
        bool run_in_progress = false;
        std::optional<sim::presentation::BombingRunCamera> camera;
    };
    struct Unit {
        ObjectId galactic_id = objects::kNoObjectId;
        int32_t clip_type = -1;
        bool can_attack = false;
        bool movable = false;
        tactical::movement::UnitView movement{};
        std::vector<tactical::movement::V2> land_path;
        std::vector<tactical::movement::SpaceWaypoint> space_path;
        ActiveOrders orders;
        std::vector<QueuedOrder> queued;
        UnitHudStatus hud;
        std::vector<BuildOptionInfo> build_options;  // a production builder's options
        // #811: combat (has_combat_unit = combat)
        struct Hardpoint {
            ObjectId target = objects::kNoObjectId;
            bool destroyed = false, targetable = true, disabled = false;
            tactical::combat::HardpointKind kind{};
            float max = 0.0f, health = 0.0f;
            std::vector<int32_t> repaired_by;  // players repairing it
            bool placed = false;               // hardpoint_world answers `world`
            tactical::Vec3 world{};
        };
        bool combat = false;
        int32_t owner = -1;
        uint32_t flags = 0;
        uint32_t desc_index = 0;
        tactical::Vec3 position{}, facing{};
        float health = 0.0f, max_health = 0.0f, shield = 0.0f, radius = 0.0f;
        ObjectId target = objects::kNoObjectId;
        tactical::combat::CanHit hit = tactical::combat::CanHit::NoTarget;  // can_hit against any target
        bool repairs_hardpoints = false;
        float station_weapon = -1.0f;
        uint8_t fire_at_position = 0;
        std::vector<Hardpoint> hardpoints;
        // movement
        uint32_t movement_mask = 0;
        std::optional<tactical::movement::V2> team_slot;
        bool departing = false;  // hyperspace
        // abilities and garrison
        ObjectId container = objects::kNoObjectId;  // the team container
        ObjectId holder = objects::kNoObjectId;     // contained_by
        std::vector<ObjectId> members;              // as a container
        std::set<uint8_t> active, abilities, autofire;
        std::map<uint8_t, tactical::abilities::UnitAbilityRecord> records;
        ObjectId special_target = objects::kNoObjectId;  // any ability name
        bool stealthed = false;
        bool gravity_field = false;
        // special weapons
        uint8_t sw_kinds = 0;
        float sw_readiness = -1.0f;
        float tsw_eta = 0.0f;
        // #812 snapshot fill
        int32_t engines_online = -1;  // < 0: no engine state
        uint32_t engine_reenable = 0;
        bool has_attitude = false;
        float holster = -1.0f;  // #728 holster_draw
        float roll = 0.0f, pitch = 0.0f;
        bool fog_hidden = false;      // fog_object_hidden for every player
    };
    struct CapturePoint {
        ObjectId id = objects::kNoObjectId;
        int32_t owner = -1, pending = -1;
        float progress = 0.0f;
    };

    std::map<int32_t, Player> players;
    std::map<ObjectId, Unit> units;
    std::vector<std::pair<int32_t, int32_t>> enemies;  // (a, b) pairs, either order
    std::vector<IconLink> icons;                       // ascending unit id
    std::vector<sim::FleetGroup> groups;                    // creation order
    bool groups_on = false;
    std::map<ObjectId, commands::RejectReason> reinforce_refusals;
    bool production_on = false;
    int32_t production_price = 0;
    ObjectId tsw = objects::kNoObjectId;
    int32_t tsw_state_value = -1;
    uint32_t frame_value = 0;
    bool done = false, holding = false;
    uint32_t hold_frames = 0;
    int32_t retreater = -1, point_timer = -1, point_leader = -1;
    float retreat_seconds = 0, moving_threshold = 0;
    ObjectId lead = objects::kNoObjectId;
    std::vector<sim::presentation::StationUpgrade> upgrades;
    terrain::MapData map_data;
    uint32_t environment = 0;
    const tactical::combat::WeatherData* weather_table = nullptr;
    Vec3 initial_look{};
    bool type_hidden = false, setup_phase = false;
    bool garrison_allowed = false, target_allowed = false, planet_ok = false;
    sim::LandDropShape drop_shape{};
    bool drop_clear = false, reinforce_allowed = false;
    float retreat_allowed = 1.0f;
    float retreat_countdown = -1.0f;
    // #811
    bool space = false;
    tactical::combat::CombatData combat_tables;
    std::vector<tactical::combat::DeathEvent> death_log;
    std::vector<tactical::combat::DamageEvent> damage_log;
    std::vector<tactical::combat::HitEvent> hit_log;
    std::vector<tactical::combat::ShotEvent> shot_log;
    std::vector<tactical::combat::ObjectId> cough_log;
    std::vector<tactical::combat::HardpointEvent> hardpoint_log;
    std::vector<tactical::combat::BaseShieldSetState> base_shield_log;
    std::vector<tactical::combat::ProjectileView> projectiles;  // serial order
    tactical::movement::PassabilityGrid grid;
    std::vector<tactical::abilities::AbilityActivation> activation_log;
    std::vector<tactical::abilities::AbilityEvent> ability_log;
    std::vector<tactical::abilities::SpecialAbilityDesc> specials;  // special_desc(index)
    std::set<int32_t> weather_affected_players;
    std::map<uint32_t, uint16_t> reserve_assignment;  // absent: kAssignDefault
    std::vector<tactical::combat::HeroClashManager::Clash> clashes;
    std::vector<tactical::combat::HeroClashManager::ActionClash> action_clashes;
    std::vector<tactical::combat::HeroClashManager::EndEvent> clash_ends;
    std::vector<tactical::combat::HeroClashManager::LineEvent> clash_lines;  // #655
    const tactical::combat::HeroClashData* clash_data = nullptr;
    bool weather_on = false;
    tactical::combat::WeatherType weather_kind = tactical::combat::WeatherType::Clear;
    float weather_level = 1.0f, lightning = 0.0f, fog_alpha = 0.0f;
    std::vector<tactical::abilities::SpaceField> fields;
    uint32_t field_kinds = 0;  // the field kinds at every point
    bool captures_on = false;
    std::vector<CapturePoint> capture_points;
    // #1579 synthetic visual facts, with optional live systems for focused integration tests.
    const tactical::combat::CombatSystem* combat = nullptr;
    const tactical::abilities::AbilitySystem* beam_abilities = nullptr;
    std::map<ObjectId, sim::ObjectLook> looks;
    std::map<ObjectId, std::vector<sim::BeamInput>> beam_sources;
    std::map<ObjectId, uint32_t> zap_sources;
    std::map<ObjectId, sim::JammerLook> jammers;
    std::vector<ObjectId> marked;
    std::vector<sim::AttachedEffect> effects;          // attached_effects, report order
    std::map<uint32_t, std::string> locomotors;        // type -> locomotor token
    std::map<ObjectId, sim::MapPlacementPose> poses;   // #335 map placement tilt / 0x2B ALT
    bool fog_on = false;
    tactical::fog::FogRenderView fog_view;             // every player's (its spans point at the test's storage)
    std::vector<std::pair<int32_t, int32_t>> fog_allies;  // (player, owner) pairs, either order; a player is its own ally
    bool reinforce_on = false;
    std::vector<uint8_t> reinforce_cells;
    bool reinforce_source_on = false;
    tactical::fog::ReinforceOverlaySource reinforce_source;

    Player& player(int32_t p) { return players[p]; }
    Unit& unit(ObjectId id) { return units[id]; }

    bool is_ally(int32_t a, int32_t b) const override { return a == b || !is_enemy(a, b); }
    bool is_enemy(int32_t a, int32_t b) const override {
        if (combat) return combat->is_enemy(a, b);
        for (const auto& [x, y] : enemies)
            if ((x == a && y == b) || (x == b && y == a)) return true;
        return false;
    }
    float population_used(int32_t p) const override { return get(p).population_used; }
    float population_cap(int32_t p) const override { return get(p).population_cap; }
    bool fleet_cohesion(uint8_t p) const override { return get(p).fleet_cohesion; }
    std::optional<Victory> result;
    const galactic::BattleRequest* request = nullptr;
    bool raid = false;
    const sim::BattleRecords* records = nullptr;
    std::optional<Victory> victory() const override { return result; }
    const galactic::BattleRequest* battle_request() const override { return request; }
    bool land_raid() const override { return raid; }
    const sim::BattleRecords* tick_records() const override { return records; }
    std::optional<int32_t> sell_refund(const objects::ObjectStore&, uint8_t, ObjectId) const override { return std::nullopt; }
    std::vector<sim::FleetGroups::LockedMove> fleet_move_preview(const sim::TacticalMode&, uint8_t,
                                                    std::span<const ObjectId>, float, float, float) const override { return {}; }
    uint32_t frame() const override { return frame_value; }
    bool finished() const override { return done; }
    bool end_hold_active() const override { return holding; }
    uint32_t end_hold_frames_left() const override { return hold_frames; }
    int32_t retreat_refusal(int32_t player) const override { return get(player).retreat_refusal; }
    int32_t retreating_player() const override { return retreater; }
    float retreat_seconds_left() const override { return retreat_seconds; }
    int32_t control_point_timer() const override { return point_timer; }
    int32_t control_point_leader() const override { return point_leader; }
    ObjectId lead_object() const override { return lead; }
    ObjectId galactic_unit(ObjectId id) const override { return u(id) ? u(id)->galactic_id : objects::kNoObjectId; }
    std::span<const sim::presentation::StationUpgrade> station_upgrades() const override { return upgrades; }
    bool engine_moving(float speed) const override { return speed > 0.0f && speed >= moving_threshold; }

    const terrain::MapData& map() const override { return map_data; }
    uint32_t terrain_type() const override { return space ? 7u : map_data.info.counts[4]; }
    uint32_t environment_index() const override { return environment; }
    const tactical::combat::WeatherData* weather_data() const override { return weather_table; }
    Vec3 start_look_at(const sim::TacticalMode&, int32_t) const override { return initial_look; }
    int32_t world_clip_type(ObjectId id) const override { return u(id) ? u(id)->clip_type : -1; }
    bool bombing_run_in_progress(int32_t player) const override { return get(player).run_in_progress; }
    bool bombing_run_camera(int32_t player, sim::presentation::BombingRunCamera& out) const override {
        const auto& camera = get(player).camera;
        if (!camera) return false;
        out = *camera;
        return true;
    }
    bool fog_type_hidden(int32_t, objects::TypeIndex, int32_t, const Vec3&, bool) const override { return type_hidden; }
    bool fog_setup_phase() const override { return setup_phase; }
    const tactical::fog::FogGrid* fog_grid(int32_t player) const override { return get(player).fog_grid; }

    bool can_garrison(ObjectId, ObjectId) const override { return garrison_allowed; }
    bool sw_can_target(const sim::TacticalMode&, ObjectId, ObjectId) const override { return target_allowed; }
    bool tsw_planet_ok() const override { return planet_ok; }
    sim::LandDropShape land_drop_shape(uint32_t) const override { return drop_shape; }
    float player_drop_yaw(int32_t player) const override { return get(player).drop_yaw; }
    float space_drop_facing_deg(int32_t player) const override { return get(player).drop_yaw; }
    bool setup_drop_clear(const sim::TacticalMode&, ObjectId, float, float) const override { return drop_clear; }
    bool reinforce_point_ok(const sim::TacticalMode&, int32_t, ObjectId, float, float) const override { return reinforce_allowed; }
    std::vector<IconLink> icon_links() const override { return icons; }
    UnitHudStatus unit_hud_status(ObjectId id) const override { return u(id) ? u(id)->hud : UnitHudStatus{}; }
    bool unit_bribed(ObjectId id) const override { return u(id) && u(id)->hud.bribed; }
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
    ActiveOrders active_orders(ObjectId id) const override { return u(id) ? u(id)->orders : ActiveOrders{}; }
    std::vector<QueuedOrder> queued_orders(ObjectId id) const override { return u(id) ? u(id)->queued : std::vector<QueuedOrder>{}; }
    std::map<ObjectId, float> bribe_costs;
    float bribe_cost(std::span<const uint32_t> users, ObjectId target) const override {
        const auto it = bribe_costs.find(target);
        return users.empty() || it == bribe_costs.end() ? 0.0f : it->second;
    }
    std::string_view spent_flame_emitter(ObjectId) const override { return {}; }
    std::optional<tactical::abilities::AbilityDisplay> ability_display(ObjectId id, uint8_t type) const override {
        if (!has_ability(id, type)) return std::nullopt;
        tactical::abilities::AbilityDisplay state;
        state.active = u(id)->active.count(type) != 0;
        state.autofire = ability_autofire(id, type);
        state.enabled = true;
        if (const auto* record = ability_record(id, type)) state.set_text(*record);
        return state;
    }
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
    bool production_enabled() const override { return production_on; }
    std::vector<BuildOptionInfo> station_build_options(const objects::ObjectStore&, int32_t, ObjectId builder) const override {
        return u(builder) ? u(builder)->build_options : std::vector<BuildOptionInfo>{};
    }
    int32_t tactical_price(objects::TypeIndex) const override { return production_price; }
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
    bool bombing_run_target_valid(int32_t p, ::alamo::Vec3 t) const override {
        const Player& pl = get(p);
        return pl.bombing_run_target_ok && pl.bombing_run_target_ok(t);
    }
    bool bombardment_target_valid(int32_t p, ::alamo::Vec3 t) const override {
        const Player& pl = get(p);
        return pl.bombardment_target_ok && pl.bombardment_target_ok(t);
    }
    objects::TypeIndex bombing_run_bomber_type(int32_t p) const override { return get(p).bomber_type; }
    objects::TypeIndex bombardment_ship_type(int32_t p) const override { return get(p).bombard_ship_type; }
    ObjectId first_tsw() const override { return tsw; }
    int32_t tsw_state(ObjectId id) const override { return id == tsw && tsw != objects::kNoObjectId ? tsw_state_value : -1; }
    int32_t retreat_block(int32_t p) const override { return get(p).retreat_block; }
    bool retreat_cancellable(int32_t p) const override { return get(p).retreat_cancellable; }
    float retreat_allowed_progress(int32_t) const override { return retreat_allowed; }
    float retreat_countdown_progress() const override { return retreat_countdown; }
    // #812 snapshot fill (is_space / contained_by: #811 below)
    sim::ObjectLook object_look(ObjectId id) const override {
        if (auto it = looks.find(id); it != looks.end()) return it->second;
        return combat ? sim::combat_look(*combat, id, frame()) : sim::ObjectLook{};
    }
    void weakness_marks(std::vector<ObjectId>& out) const override { out = marked; }
    std::string_view ability_particle(ObjectId, uint8_t) const override { return {}; }
    bool turret_pose(ObjectId id, uint32_t hp, float& pitch, float& yaw) const override {
        return combat && combat->hardpoint_turret_pose(id, hp, pitch, yaw);
    }
    void beam_inputs(ObjectId id, std::vector<sim::BeamInput>& out) const override {
        if (beam_abilities && combat) return sim::collect_beams(*beam_abilities, *combat, id, out);
        out.clear();
        if (auto it = beam_sources.find(id); it != beam_sources.end()) out = it->second;
    }
    uint32_t zap_source(ObjectId id) const override {
        if (auto it = zap_sources.find(id); it != zap_sources.end()) return it->second;
        return beam_abilities ? sim::active_zap(*beam_abilities, id) : 0;
    }
    sim::JammerLook jammer(ObjectId id) const override {
        if (auto it = jammers.find(id); it != jammers.end()) return it->second;
        return {};
    }
    sim::VisualEvents visual_events() const override { return {}; }
    void applied_specials(ObjectId, std::vector<tactical::abilities::AppliedSpecialView>& out) const override { out.clear(); }
    sim::EffectLook effect_look(ObjectId, std::vector<tactical::abilities::AppliedSpecialView>& applied) const override {
        applied.clear();
        return {};
    }
    ObjectId special_actor(ObjectId, uint32_t) const override { return objects::kNoObjectId; }
    std::span<const sim::AttachedEffect> attached_effects() const override { return effects; }
    int32_t engines_online(ObjectId id) const override { return u(id) ? u(id)->engines_online : -1; }
    uint32_t engine_reenable_frame(ObjectId id) const override { return u(id) ? u(id)->engine_reenable : 0u; }
    std::string_view locomotor_token(uint32_t type) const override {
        const auto it = locomotors.find(type);
        return it == locomotors.end() ? std::string_view{} : std::string_view(it->second);
    }
    bool unit_attitude(ObjectId id, float& roll_rad, float& pitch_rad) const override {
        if (!u(id) || !u(id)->has_attitude) return false;
        roll_rad = u(id)->roll;
        pitch_rad = u(id)->pitch;
        return true;
    }
    float holster_draw(ObjectId id) const override { return u(id) ? u(id)->holster : -1.0f; }
    bool map_placement_pose(ObjectId id, sim::MapPlacementPose& out) const override {
        const auto it = poses.find(id);
        if (it == poses.end()) return false;
        out = it->second;
        return true;
    }
    bool has_fog() const override { return fog_on; }
    tactical::fog::FogRenderView fog_render_view(int32_t) const override { return fog_view; }
    bool fog_allied(int32_t p, int32_t owner) const override {
        if (p == owner) return true;
        for (const auto& [x, y] : fog_allies)
            if ((x == p && y == owner) || (x == owner && y == p)) return true;
        return false;
    }
    bool fog_object_hidden(int32_t, ObjectId id, bool) const override { return u(id) && u(id)->fog_hidden; }
    bool pad_hidden(int32_t, ObjectId) const override { return false; }
    bool fog_reinforce_overlay(int32_t, std::vector<uint8_t>& out) const override {
        if (!reinforce_on) return false;
        out = reinforce_cells;
        return true;
    }
    bool fog_reinforce_source(int32_t player, tactical::fog::ReinforceOverlaySource& out) const override {
        if (!reinforce_source_on) {
            out = {};
            out.player = player;
            return false;
        }
        out = reinforce_source;
        if (out.player < 0) out.player = player;
        return out.valid;
    }

    // #811
    bool is_space() const override { return space; }
    ObjectId contained_by(ObjectId id) const override { return u(id) ? u(id)->holder : objects::kNoObjectId; }
    bool has_combat_unit(ObjectId id) const override { return combat ? combat->has_unit(id) : c(id) != nullptr; }
    size_t combat_unit_count() const override {
        size_t n = 0;
        for (const auto& [id, x] : units) n += x.combat ? 1 : 0;
        return n;
    }
    ObjectId combat_unit_at(size_t index) const override {
        for (const auto& [id, x] : units)
            if (x.combat && index-- == 0) return id;
        return objects::kNoObjectId;
    }
    int32_t combat_owner(ObjectId id) const override { return c(id) ? c(id)->owner : -1; }
    uint32_t combat_flags(ObjectId id) const override { return c(id) ? c(id)->flags : 0u; }
    uint32_t combat_desc_index(ObjectId id) const override { return c(id) ? c(id)->desc_index : 0u; }
    const tactical::combat::CombatData& combat_data() const override { return combat_tables; }
    tactical::Vec3 combat_position(ObjectId id) const override { return c(id) ? c(id)->position : tactical::Vec3{}; }
    tactical::Vec3 combat_facing(ObjectId id) const override { return c(id) ? c(id)->facing : tactical::Vec3{}; }
    float health(ObjectId id) const override { return c(id) ? c(id)->health : 0.0f; }
    float max_health(ObjectId id) const override { return c(id) ? c(id)->max_health : 0.0f; }
    float shield_fraction(ObjectId id) const override { return c(id) ? c(id)->shield : 0.0f; }
    bool base_shield_on(ObjectId) const override { return false; }
    float target_radius(ObjectId id) const override { return c(id) ? c(id)->radius : 0.0f; }
    ObjectId current_target(ObjectId id) const override { return c(id) ? c(id)->target : objects::kNoObjectId; }
    tactical::combat::CanHit can_hit(ObjectId attacker, ObjectId) const override {
        return c(attacker) ? c(attacker)->hit : tactical::combat::CanHit::NoTarget;
    }
    bool can_repair_hardpoints(ObjectId id) const override { return c(id) && c(id)->repairs_hardpoints; }
    float station_weapon_readiness(ObjectId id) const override { return c(id) ? c(id)->station_weapon : -1.0f; }
    uint8_t fire_at_position_state(ObjectId id) const override { return c(id) ? c(id)->fire_at_position : uint8_t{0}; }
    uint32_t hardpoint_count(ObjectId id) const override { return combat ? combat->hardpoint_count(id) : c(id) ? static_cast<uint32_t>(c(id)->hardpoints.size()) : 0u; }
    ObjectId hardpoint_target(ObjectId id, uint32_t hp) const override { return h(id, hp) ? h(id, hp)->target : objects::kNoObjectId; }
    bool hardpoint_destroyed(ObjectId id, uint32_t hp) const override { return combat ? combat->hardpoint_destroyed(id, hp) : h(id, hp) && h(id, hp)->destroyed; }
    bool hardpoint_targetable(ObjectId id, uint32_t hp) const override { return h(id, hp) && h(id, hp)->targetable; }
    bool hardpoint_disabled(ObjectId id, uint32_t hp) const override { return h(id, hp) && h(id, hp)->disabled; }
    tactical::combat::HardpointKind hardpoint_kind(ObjectId id, uint32_t hp) const override {
        return h(id, hp) ? h(id, hp)->kind : tactical::combat::HardpointKind{};
    }
    float hardpoint_max(ObjectId id, uint32_t hp) const override { return h(id, hp) ? h(id, hp)->max : 0.0f; }
    float hardpoint_health(ObjectId id, uint32_t hp) const override { return h(id, hp) ? h(id, hp)->health : 0.0f; }
    bool hardpoint_repaired_by(ObjectId id, uint32_t hp, int32_t player) const override {
        const Unit::Hardpoint* p = h(id, hp);
        return p && std::find(p->repaired_by.begin(), p->repaired_by.end(), player) != p->repaired_by.end();
    }
    bool hardpoint_world(ObjectId id, int32_t hp, tactical::Vec3& out) const override {
        const Unit::Hardpoint* p = hp >= 0 ? h(id, static_cast<uint32_t>(hp)) : nullptr;
        if (!p || !p->placed) return false;
        out = p->world;
        return true;
    }
    uint32_t live_hardpoints(ObjectId id, tactical::combat::HardpointKind kind) const override {
        uint32_t n = 0;
        if (const Unit* x = c(id))
            for (const Unit::Hardpoint& p : x->hardpoints) n += p.kind == kind && !p.destroyed && !p.disabled ? 1 : 0;
        return n;
    }
    std::span<const tactical::combat::DeathEvent> deaths() const override { return death_log; }
    std::span<const tactical::combat::DamageEvent> damage_events() const override { return damage_log; }
    std::span<const tactical::combat::HitEvent> hit_events() const override { if (combat) return combat->hit_events(); return hit_log; }
    std::span<const tactical::combat::ShotEvent> shot_events() const override { return shot_log; }
    std::map<int32_t, std::string> hardpoint_fire;
    std::string_view hardpoint_fire_sfx(int32_t hardpoint) const override {
        const auto it = hardpoint_fire.find(hardpoint);
        return it == hardpoint_fire.end() ? std::string_view() : std::string_view(it->second);
    }
    std::span<const tactical::combat::ObjectId> cough_events() const override { return cough_log; }
    std::span<const tactical::combat::HardpointEvent> hardpoint_events() const override { if (combat) return combat->hardpoint_events(); return hardpoint_log; }
    std::span<const tactical::combat::BaseShieldSetState> base_shield_set_states() const override { return base_shield_log; }
    size_t projectile_count() const override { return projectiles.size(); }
    tactical::combat::ProjectileView projectile(size_t index) const override { return projectiles[index]; }
    std::vector<ObjectId> movement_unit_ids() const override {
        std::vector<ObjectId> ids;
        for (const auto& [id, x] : units)
            if (x.movable) ids.push_back(id);
        return ids;
    }
    bool team_slot(ObjectId member, ObjectId& container, tactical::movement::V2& slot) const override {
        const auto* unit = u(member);
        if (!unit || !unit->team_slot) return false;
        container = unit->container;
        slot = *unit->team_slot;
        return true;
    }
    const tactical::movement::PassabilityGrid& passability() const override { return grid; }
    uint32_t movement_mask(ObjectId id) const override { return u(id) ? u(id)->movement_mask : 0u; }
    bool hyperspace_departing(ObjectId id) const override { return u(id) && u(id)->departing; }
    ObjectId container_of(ObjectId id) const override { return u(id) ? u(id)->container : objects::kNoObjectId; }
    std::span<const ObjectId> members_of(ObjectId id) const override {
        return u(id) ? std::span<const ObjectId>(u(id)->members) : std::span<const ObjectId>{};
    }
    bool ability_active(ObjectId id, uint8_t a) const override { return u(id) && u(id)->active.count(a) != 0; }
    bool has_ability(ObjectId id, uint8_t a) const override { return u(id) && u(id)->abilities.count(a) != 0; }
    bool ability_autofire(ObjectId id, uint8_t a) const override { return u(id) && u(id)->autofire.count(a) != 0; }
    const tactical::abilities::UnitAbilityRecord* ability_record(ObjectId id, uint8_t a) const override {
        if (!u(id)) return nullptr;
        const auto it = u(id)->records.find(a);
        return it == u(id)->records.end() ? nullptr : &it->second;
    }
    const tactical::abilities::SpecialAbilityDesc* special_desc(uint32_t index) const override {
        return index < specials.size() ? &specials[index] : nullptr;
    }
    ObjectId special_target(ObjectId id, uint32_t) const override { return u(id) ? u(id)->special_target : objects::kNoObjectId; }
    bool is_stealthed(ObjectId id, uint32_t) const override { return u(id) && u(id)->stealthed; }
    bool weather_affected(int32_t p) const override { return weather_affected_players.count(p) != 0; }
    bool gravity_field_on(ObjectId id) const override { return u(id) && u(id)->gravity_field; }
    std::span<const tactical::abilities::AbilityActivation> ability_activations() const override { return activation_log; }
    std::span<const tactical::abilities::AbilityEvent> ability_events() const override { if (beam_abilities) return beam_abilities->events(); return ability_log; }
    uint8_t special_weapon_kinds(ObjectId id) const override { return u(id) ? u(id)->sw_kinds : uint8_t{0}; }
    float special_weapon_readiness(ObjectId id, uint32_t) const override { return u(id) ? u(id)->sw_readiness : -1.0f; }
    float tsw_eta_seconds(ObjectId id, tactical::Vec3) const override { return u(id) ? u(id)->tsw_eta : 0.0f; }
    const sim::FleetGroup* fleet_group_of(ObjectId id) const override {
        for (const sim::FleetGroup& g : groups)
            for (const sim::FleetMember& m : g.members)
                if (m.id == id) return &g;
        return nullptr;
    }
    uint16_t fleet_reserve_assignment(uint32_t reserve) const override {
        const auto it = reserve_assignment.find(reserve);
        return it == reserve_assignment.end() ? commands::kAssignDefault : it->second;
    }
    std::span<const tactical::combat::HeroClashManager::Clash> hero_clashes() const override { return clashes; }
    std::span<const tactical::combat::HeroClashManager::ActionClash> hero_action_clashes() const override { return action_clashes; }
    std::span<const tactical::combat::HeroClashManager::EndEvent> hero_clash_ends() const override { return clash_ends; }
    std::span<const tactical::combat::HeroClashManager::LineEvent> hero_clash_lines() const override { return clash_lines; }
    const tactical::combat::HeroClashData* hero_clash_data() const override { return clash_data; }
    bool weather_active() const override { return weather_on; }
    tactical::combat::WeatherType weather_type() const override { return weather_kind; }
    float weather_intensity() const override { return weather_level; }
    float weather_lightning() const override { return lightning; }
    float weather_fog_alpha() const override { return fog_alpha; }
    std::span<const tactical::abilities::SpaceField> space_fields() const override { return fields; }
    uint32_t field_kinds_at(float, float) const override { return field_kinds; }
    bool capture_points_enabled() const override { return captures_on; }
    size_t capture_point_count() const override { return captures_on ? capture_points.size() : 0; }
    ObjectId capture_point_at(size_t index) const override { return capture_points[index].id; }
    int32_t capture_owner(ObjectId id) const override { return cp(id) ? cp(id)->owner : -1; }
    int32_t capture_pending(ObjectId id) const override { return cp(id) ? cp(id)->pending : -1; }
    float capture_progress(ObjectId id) const override { return cp(id) ? cp(id)->progress : 0.0f; }

private:
    const Unit* c(ObjectId id) const {
        const Unit* x = u(id);
        return x && x->combat ? x : nullptr;
    }
    const Unit::Hardpoint* h(ObjectId id, uint32_t hp) const {
        const Unit* x = c(id);
        return x && hp < x->hardpoints.size() ? &x->hardpoints[hp] : nullptr;
    }
    const CapturePoint* cp(ObjectId id) const {
        for (const CapturePoint& p : capture_points)
            if (p.id == id) return &p;
        return nullptr;
    }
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
