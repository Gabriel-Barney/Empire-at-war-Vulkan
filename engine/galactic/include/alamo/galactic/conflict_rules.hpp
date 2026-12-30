// Conflict data loaded with GameData, independent of the running campaign and its conflict manager.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/galactic/auto_resolve.hpp"
#include "alamo/galactic/galactic_ids.hpp"

namespace alamo::data {
class GameDatabase;
}
namespace alamo::objects {
class GameObjectTypes;
}

namespace alamo::galactic {

struct GalacticRules;

struct ConflictTypeInfo {
    uint64_t categories = 0;                  // CategoryMask
    int32_t population = 0;                   // Population_Value
    int32_t space_population_override = -1;   // Space_Override_Population_Value (-1 = not set)
    int32_t land_population_override = -1;    // Land_Override_Population_Value (-1 = not set; trl2 t02, pop(T, 1) 0x373500)
    bool hero = false;                        // Is_Named_Hero
    bool super_killer = false;                // Is_Super_Weapon_Killer [L field name]
    // trl2 t07 (BATTLE_TRANSITIONS §2.3 rule 1, bit 0x2c of table 2 [H]): TACTICAL_SUPER_WEAPON in the space behaviours;
    // such a unit always goes to the space battle's start force.
    bool super_weapon = false;
    bool prevents_story_autoresolve = false;  // Prevents_Story_Campaign_Autoresolve (MCX4_T09_RE_ANSWERS Q5)
    bool combatant = true;  // STARSHIP_COMBATANT behaviour (interface 0x13), implicit for what has health or power (#2157)
    std::vector<std::pair<uint8_t, float>> strength_bonus;  // Unit_Strength_* pairs of <Abilities> (Q9; ArCombatant)
    // mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §9 / §13): Respawn_Whole_Team_When_Killed (type +0x16) on a company member: its
    // death kills the whole company (the TRANSPORT branch of 0x48eb10), which then respawns. `company`: the type lists
    // Company_Units (a galactic transport; Squadron_Units holders take the TEAM branch, which does not read the flag).
    bool respawn_whole_team = false;
    bool company = false;
    uint32_t unique_space_unit = kNoIndex;  // Unique_Space_Unit (+0x1b50): stands in for the unit in space (0x60c710)
    // #2147: a company's Company_Transport_Unit, which flies in space battles; kNoIndex when it has none, or one with
    // Can_Participate_In_Space_Battle No (type +0x2e, 0x2a00b0 [H]).
    uint32_t space_transport = kNoIndex;
    float toughness = 0.0f;  // Tactical_Health + Shield_Points: the start ship with the most is the flagship (0x2a00b0 [H])
    std::vector<std::pair<uint32_t, int32_t>> members;  // Squadron_Units / Company_Units: (type, count), first-seen order
    // #193: Starting_Spawned_Units_Tech_0..5, (type, count) in list order (repeated tags appended), per tech slot.
    std::array<std::vector<std::pair<uint32_t, int32_t>>, 6> spawned;
    int32_t bounty = 0;                       // a2m r2: the type's own bounty, rounded (bounty.hpp type_bounty)
    uint32_t lower_starbase = kNoIndex;       // next lower starbase level type (last name digit - 1) [M]
    // planet types
    std::string space_map, land_map;          // Space_Tactical_Map / Land_Tactical_Map (trimmed)
    int32_t terrain = -1;                     // TEMPERATE 0 .. URBAN 6, SPACE 7; -1 unknown
};
struct ConflictFactionInfo {
    float space_unit_cap = 20.0f;             // Space_Tactical_Unit_Cap (+0x2cd0)
    float space_retreat_countdown = 10.0f;    // Space_Retreat_Countdown_Seconds (+0x20b0)
    float land_retreat_countdown = 10.0f;     // Land_Retreat_Countdown_Seconds (+0x2190)
    // Space_ / Land_Retreat_Units_Damaged_Mod_Factor (+0x20b8 / +0x2198; TACTICAL_COMBAT §3.6 step 9). FoC: Rebel / Empire
    // 4.0 / 2.0, Underworld 2.0 / 2.0; 1.0 [port] for factions without the tag (none of them retreats).
    float space_retreat_damage_mod = 1.0f;
    float land_retreat_damage_mod = 1.0f;
    // trn1 t06 (MOVEMENT §3.4 item 6, 0x376990): Space_ / Land_Retreat_Pursue_Max_Speed_Mod_Factor (+0x20b4 / +0x2194;
    // faction ctor default 1.0 [H]): the speed factor of this faction's units while another player retreats. FoC: Rebel /
    // Empire 3.0 / 2.0, Underworld 2.0 / 2.0.
    float space_retreat_pursue = 1.0f;
    float land_retreat_pursue = 1.0f;
    // s78n t14 part B (FIGHTER_FLYING §7.1, 0x5c8890): Scatters_From_Crushers (+0x2f88): the faction's infantry squads flee
    // from a hostile crusher's collision path. FoC: true for every faction entry but the Empire; [port] false when unset.
    bool scatters_from_crushers = false;
    int32_t map_faction = 0;                  // random-map faction index: Rebel 0, Empire 1, Pirates 2, Underworld 4, Hutts 5
    // Land_Skirmish_Unit_Cap_By_Player_Count (+0x2cd8): (player count, unit cap) keys in file order (shipped 0,10, 1,10, 8,5).
    // t50 / skai: unit_cap_for_players() evaluates it (SKIRMISH_SETUP §6: linear, 0 outside the keys, integer part).
    std::vector<std::pair<float, float>> land_skirmish_unit_cap;
    float unit_cap_for_players(float players) const;  // < 0: the faction has no curve
};
struct ConflictRules {
    AutoResolveConstants auto_resolve;
    ContrastTable contrast;
    float overrun_multiple = 0.0f;            // Overrun_Auto_Resolve_Multiple (vanilla commented out: 0 = off)
    bool queue_tactical_battles = true;       // Strategic_Queue_Tactical_Battles
    bool always_bypass_autoresolve = false;   // AlwaysBypassAutoResolve (MCX4_T09_RE_ANSWERS Q3: the banner only)
    float space_auto_resolve_delay = 0.01f;   // Space_Auto_Resolve_Delay_Seconds
    float land_auto_resolve_delay = 0.01f;    // Land_Auto_Resolve_Delay_Seconds
    float space_retreat_allowed = 30.0f;      // Space_Retreat_Allowed_Countdown_Seconds
    float land_retreat_allowed = 30.0f;       // Land_Retreat_Allowed_Countdown_Seconds
    bool land_base_destruction_forces_retreat = false;   // Land_Base_Destruction_Forces_Retreat
    bool space_station_destruction_forces_retreat = false;  // Space_Station_Destruction_Forces_Retreat
    uint64_t super_category = 0;              // GameObjectCategoryType "Super"
    // a2m r2 (A2M_R2_RE_B §2.3 case B): the NalHutta / NalHutta_Story types (0x407e00 by name), resolved ones only.
    std::vector<uint32_t> nalhutta_types;
    // OI galactic (TACTICAL_GAPS 4.2): land force split 0x2bc6a0.
    std::vector<std::string> preferred_pathfinder_types;  // Preferred_Pathfinder_Types (GC +0x119f0), order kept
    std::string raid_required_faction;                     // Raid_Force_Required_Faction (+0x11750), empty = any
    uint64_t raid_free_mask = 0, raid_limited_mask = 0;    // Raid_Force_Free / _Limited_Object_Category_Mask
    int32_t raid_max_limited = 0, raid_max_heroes = 0;     // Raid_Force_Max_Limited_Objects / _Max_Heros
    std::vector<ConflictTypeInfo> types;      // by TypeIndex (shorter = defaults)
    std::vector<ConflictFactionInfo> factions;  // by GalacticRules faction index (shorter = defaults)

    const ConflictTypeInfo& type(uint32_t t) const;
    const ConflictFactionInfo& faction(uint32_t f) const;
};

// GameConstants, FactionFiles (caps, retreat countdowns), the typed object view and
// Data\Scripts\Library\PGAICommands.lua (contrast table). Missing pieces keep the defaults (diagnostics).
bool load_conflict_rules(const FileProvider& provider, const data::GameDatabase& db, const objects::GameObjectTypes& types,
                         const GalacticRules& galactic, ConflictRules& out, std::vector<std::string>* diagnostics = nullptr);

}  // namespace alamo::galactic
