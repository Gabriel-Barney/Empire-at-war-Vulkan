// #1936 (18b): Galactic order admission, copied-data local previews, stable object/ownership refs, and
// special-dialog / battle-choice request builders. Everything here reads strictly from immutable
// render::GalacticPanelSnapshot data — zero live GalacticSim* or GameSession* reads.
#pragma once
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/galactic/conflict_types.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"

namespace alamo::game {

// Snapshot-backed galactic object lookup (planets, fleets, fleet members, structures, surface units).
struct GalacticObjectInfo {
    uint32_t id = 0;
    uint32_t handle_slot = 0;
    uint32_t handle_gen = 0;
    uint32_t type = galactic::kNoIndex;
    int32_t owner = -1;
    std::string_view name;
};

struct GalacticStableRefs {
    std::optional<StableObjectRef> actor;
    std::optional<StableObjectRef> target;
};

enum class GalacticSpecialActionKind : uint8_t {
    ActivateFleet = 0,
    BlackMarket,
    Sabotage,
    Hack,
    Corrupt,
    Slice,
    Neutralize,
    BattleChoice,
    BeginLinked,
};

struct GalacticSpecialAction {
    GalacticSpecialActionKind kind = GalacticSpecialActionKind::ActivateFleet;
    uint32_t planet_id = 0;
    uint32_t unit_or_fleet_id = 0;
    uint32_t item_or_type = 0;
    uint32_t target_id = 0;
    size_t row = 0;
    int8_t corruption_type = -1;
    galactic::BattleChoice battle_choice = galactic::BattleChoice::Fight;

    static GalacticSpecialAction activate_fleet(uint32_t fleet_id, uint32_t planet_id) {
        return {GalacticSpecialActionKind::ActivateFleet, planet_id, fleet_id};
    }
    static GalacticSpecialAction black_market(uint32_t item) {
        return {GalacticSpecialActionKind::BlackMarket, 0, 0, item};
    }
    static GalacticSpecialAction sabotage(uint32_t target) {
        return {GalacticSpecialActionKind::Sabotage, 0, 0, 0, target};
    }
    static GalacticSpecialAction hack() { return {GalacticSpecialActionKind::Hack}; }
    static GalacticSpecialAction corrupt(int8_t type) {
        return {GalacticSpecialActionKind::Corrupt, 0, 0, 0, 0, 0, type};
    }
    static GalacticSpecialAction slice(uint32_t type) {
        return {GalacticSpecialActionKind::Slice, 0, 0, type};
    }
    static GalacticSpecialAction neutralize(size_t row) {
        return {GalacticSpecialActionKind::Neutralize, 0, 0, 0, 0, row};
    }
    static GalacticSpecialAction choose_battle(galactic::BattleChoice choice) {
        return {GalacticSpecialActionKind::BattleChoice, 0, 0, 0, 0, 0, -1, choice};
    }
    static GalacticSpecialAction begin_linked() { return {GalacticSpecialActionKind::BeginLinked}; }
};

// Pure copied-data queries replacing live GalacticSim / GameSession presentation reads.
std::optional<GalacticObjectInfo> galactic_find_object(const render::GalacticPanelSnapshot& snap,
                                                       uint32_t object_id) noexcept;
bool galactic_move_target_revealed(const render::GalacticPanelSnapshot& snap, uint32_t planet_id) noexcept;
std::vector<PlanetIndex> galactic_drag_route_preview(const render::GalacticPanelSnapshot& snap, uint32_t fleet_id,
                                                     uint32_t target_planet_id);
std::vector<commands::EventData> galactic_slot0_consolidation(const render::GalacticPanelSnapshot& snap,
                                                              int32_t player, uint32_t planet_id);
// #1822: the generic story events of a whole-garrison order, a FleetManagement naming neither a unit nor a fleet
// (0x3d51f0 [H]: "land_to_space", and "merge_fleets" when it joins a fleet). Empty for every other command.
std::span<const std::string_view> garrison_story_events(const commands::EventData& ev);
// Filters a galactic selection against the published immutable panel snapshot (retaining only live objects owned by
// snap.local_player, sorted and deduplicated) for SelectionReconciler reconciliation without live GalacticSim reads.
std::vector<uint32_t> galactic_authoritative_selection(const render::GalacticPanelSnapshot& snap,
                                                       std::span<const uint32_t> current);

// Builds StableObjectRef(s) carrying id, slot, creation_gen, type, and expected_owner from immutable snapshot data.
std::optional<StableObjectRef> galactic_stable_ref(const render::GalacticPanelSnapshot& snap, uint32_t object_id,
                                                   bool check_owner = true) noexcept;
GalacticStableRefs galactic_stable_refs_for(const render::GalacticPanelSnapshot& snap,
                                            const commands::EventData& ev) noexcept;

// Builds a correlated AdmissionRequest for a galactic command (attaching actor_ref & target_ref with owner checks).
AdmissionRequest build_galactic_order_request(const render::GalacticPanelSnapshot* snap, uint64_t session_gen,
                                              uint64_t mode_instance, commands::EventData ev,
                                              std::optional<StableObjectRef> explicit_target = std::nullopt,
                                              uint32_t rename_object = 0, std::string rename_name = {});

// Builds a correlated AdmissionRequest for a galactic special-dialog, special-fleet, or battle-choice action
// strictly from `snap` (exact same EventData wire bytes as inline GameSession helpers).
std::optional<AdmissionRequest> build_galactic_special_request(const render::GalacticPanelSnapshot& snap,
                                                               const GalacticSpecialAction& action,
                                                               uint64_t session_gen, uint64_t mode_instance);

}  // namespace alamo::game
#endif
