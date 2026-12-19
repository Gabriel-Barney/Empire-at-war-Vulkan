// #1914 (05c): immutable copied unit, selection and allegiance facts captured at tick time so local order feedback
// (voice responses and rapid selection flash) runs immediately on the input frame without live simulation reads.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/abilities/space_fields.hpp"

namespace alamo::sim {
class BattleReadView;
}  // namespace alamo::sim

namespace alamo::game {

// Speaker resolution exit mirrored from GameAudioHost::ResponseResolve::Exit (resolve_speaker).
enum class CopiedResolveExit : uint8_t {
    Normal = 0,
    Plain = 1,
    MoveLine = 2,
    Silent = 3,
};

// Immutable per-object tactical facts copied at tick capture time for immediate local order feedback.
struct CopiedOrderUnit {
    uint32_t id = 0;
    uint64_t handle = 0;  // 64-bit ObjectHandle value (generation << 32 | slot) for stable identity
    objects::TypeIndex type = objects::kNone;
    int32_t owner = -1;
    bool active = false;
    bool alive = false;
    bool enemy_to_local = false;    // allegiance fact relative to CopiedOrderFacts::local_player
    bool counts_for_group = false;  // alive && !TEAM && !FLEET && !TRANSPORT
    bool vehicle_thief = false;     // has kEjectVehicleThief ability
    bool non_hero_ability = false;  // team's first member has unit ability #0 or #1 active
    bool bribed = false;            // unit_hud_status(id).bribed
    Vec3 position{};
    CopiedResolveExit resolve_exit = CopiedResolveExit::Normal;
    objects::TypeIndex resolve_plain_source_type = objects::kNone;
};

// Immutable tactical snapshot of unit, selection and allegiance facts published alongside the battle view.
struct CopiedOrderFacts {
    uint64_t tick = 0;
    uint64_t generation = 0;
    uint64_t mode_instance = 0;
    bool tactical = true;
    bool space = false;
    int32_t local_player = -1;
    int32_t retreating_player = -1;
    // #2043: the local player's retreat state (BattleReadView retreat_cancellable / retreat_refusal), for the HUD
    // Retreat press in dedicated play (sim_gate.hpp route_retreat).
    bool local_retreat_cancellable = false;
    int32_t local_retreat_refusal = 0;
    std::vector<uint32_t> synced_selection;   // local player's synced selection at capture tick (sorted)
    std::vector<int32_t> hostile_players;     // sorted player indices hostile to local_player
    std::vector<CopiedOrderUnit> units;       // sorted ascending by id
    std::vector<tactical::abilities::SpaceField> space_fields;
    uint32_t fallback_field_kinds = 0;  // used only when space_fields is empty (e.g. StubBattleView)

    const CopiedOrderUnit* find(uint32_t id) const;
    bool is_enemy(int32_t player) const;
    uint32_t field_kinds_at(float x, float y) const;
    size_t retained_bytes() const;
};

// Captures immutable tactical order-feedback facts on the simulation owner (const reads only).
CopiedOrderFacts capture_order_facts(const objects::ObjectStore& store, const sim::BattleReadView* battle,
                                     const objects::GameObjectTypes& types, int32_t local_player,
                                     std::span<const objects::ObjectId> synced_selection = {},
                                     uint64_t tick = 0, uint64_t generation = 0, uint64_t mode_instance = 0);

}  // namespace alamo::game
