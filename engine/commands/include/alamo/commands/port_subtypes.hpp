// The port command subtypes: every subtype of the port's own PortExtension event (id 63, event_types.hpp), in one
// table. Retail has no event 63; each subtype is a port feature or a host test hook. The headers that define a feature
// (command.hpp, fleet_group.hpp, ui orders.hpp, game_session.hpp, ...) name their subtype from here.
// The values are in recorded command streams (.acmd) and saves: never renumber or regroup one, and never reuse a
// retired one. A new subtype is added here and to kPortSubtypes; alamo_commands_tests checks that every id is distinct
// and that none falls in the Lua order range.
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

namespace alamo::commands {

namespace port_subtype {
inline constexpr uint16_t kRename = 0x524E;              // "RN" fleet / ship name (command.hpp)
inline constexpr uint16_t kFleetCohesion = 0x4643;       // "FC" fleet cohesion (event_types.hpp)
inline constexpr uint16_t kFleetGroup = 0x4647;          // "FG" fleet group orders (fleet_group.hpp)
inline constexpr uint16_t kPause = 0x5041;               // "PA" pause / resume (ui orders.hpp)
inline constexpr uint16_t kBattleChoice = 0x4243;        // "BC" the answer to a pending conflict (game_session.hpp)
inline constexpr uint16_t kTacticalAutoResolve = 0x5441; // "TA" the retreat dialog's Autoresolve (game_session.hpp)
inline constexpr uint16_t kAiDifficulty = 0x4144;        // "AD" the Gameplay options difficulty (game_session.hpp)
inline constexpr uint16_t kCheat = 0x4348;               // "CH" developer command (game battle_orders.cpp)
inline constexpr uint16_t kStoryUi = 0x5355;             // "SU" a story UI notification (game story_ui.hpp)
inline constexpr uint16_t kStoryEsc = 0x5345;            // "SE" the story cinematic Esc (sim story_session.hpp)
inline constexpr uint16_t kLaneGlobal = 0x4147;          // "AG" an AI GlobalValue.Set (sim battle_ai.cpp)
inline constexpr uint16_t kLaneHost = 0x4148;            // "AH" an AI host write (sim battle_ai.cpp)
inline constexpr uint16_t kLaneWrite = 0x4157;           // "AW" an AI lane write (lua object_bridge.hpp)
inline constexpr uint16_t kHeadlessSetPerception = 0x8001;  // headless replay hook (apps/headless main.cpp)
inline constexpr uint16_t kHeadlessSetRevealed = 0x8002;    // headless replay hook
inline constexpr uint16_t kHeadlessFleetMove = 0x8003;      // headless replay hook
// Lua object orders (lua object_bridge.hpp): subtype = kLuaOrderBase + LuaOrder (a uint8_t), so the whole range
// kLuaOrderBase .. kLuaOrderLast belongs to them.
inline constexpr uint16_t kLuaOrderBase = 0x4C00;        // "L" + order
inline constexpr uint16_t kLuaOrderLast = kLuaOrderBase + 0xFF;
}  // namespace port_subtype

struct PortSubtype {
    uint16_t id;
    std::string_view name;
};
// Every single subtype (the Lua order range is apart: port_subtype::kLuaOrderBase .. kLuaOrderLast).
inline constexpr std::array<PortSubtype, 16> kPortSubtypes{{
    {port_subtype::kRename, "Rename"},
    {port_subtype::kFleetCohesion, "FleetCohesion"},
    {port_subtype::kFleetGroup, "FleetGroup"},
    {port_subtype::kPause, "Pause"},
    {port_subtype::kBattleChoice, "BattleChoice"},
    {port_subtype::kTacticalAutoResolve, "TacticalAutoResolve"},
    {port_subtype::kAiDifficulty, "AiDifficulty"},
    {port_subtype::kCheat, "Cheat"},
    {port_subtype::kStoryUi, "StoryUi"},
    {port_subtype::kStoryEsc, "StoryEsc"},
    {port_subtype::kLaneGlobal, "LaneGlobal"},
    {port_subtype::kLaneHost, "LaneHost"},
    {port_subtype::kLaneWrite, "LaneWrite"},
    {port_subtype::kHeadlessSetPerception, "HeadlessSetPerception"},
    {port_subtype::kHeadlessSetRevealed, "HeadlessSetRevealed"},
    {port_subtype::kHeadlessFleetMove, "HeadlessFleetMove"},
}};

}  // namespace alamo::commands
