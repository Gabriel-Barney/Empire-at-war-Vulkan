// Lightweight galactic scalar sentinel IDs, enums, and POD records shared across galactic, sim, and render headers.
#pragma once
#include <cstdint>

namespace alamo::galactic {

inline constexpr uint32_t kNoIndex = 0xFFFFFFFFu;
inline constexpr int32_t kNoPlayer = -1;
inline constexpr uint32_t kNoFleet = 0xFFFFFFFFu;

// Corruption types 0..7 (GE 1.3 [M] index<->name); -1 = Corruption_None.
inline constexpr int8_t kCorruptionNone = -1;

// Player relation (player +0x370 table; L1_S4_REMAINING "Relations": 0 = allied incl. self, 1 = enemy). The values
// match lua::PlayerRelation so the Lua bridge can cast. Defaults [inferred, = the former stand-in]: Self on the
// diagonal, Neutral when either faction Is_Neutral, else Enemy.
enum class Relation : uint8_t { Self = 0, Ally = 1, Neutral = 2, Enemy = 3 };

// Planet-info display queries (REMAINING_GAPS 6.3; GUI and planet info only, no sim effect).
enum class PlanetInfo : uint8_t {
    StarbaseLevel, GroundBaseLevel, FleetContents, FleetPresence, NumFleets, GroundCompanyContents, NumGroundCompanies,
    MostPowerfulShip, SpecialStructures, PoliticalControl, CreditIncome, CreditIncomeBreakdown, MinorStealthHeroes,
    MajorStealthHeroes, ForceSensitiveHeroes
};

enum class SpecialAbilityClass : uint8_t {
    Other = 0,          // any other <Abilities> entry (kept for list order, never applied by the galactic sim)
    BlackMarket = 1,    // Black_Market_Ability (P4 1.2)
    Sabotage = 2,       // Galactic_Sabotage_Ability (P4 2.1)
    Hack = 3,           // Hack_Super_Weapon_Ability (P4 3.2)
    Corruption = 4,     // Corruption_Ability (P4 5.1)
    IncomeBonus = 5,    // Planet_Income_Bonus_Ability (P4 4.1)
    IncomeGambling = 6, // Planet_Income_Gambling_Ability (P4 4.2)
    Slicer = 7,         // Slicer_Ability (REMAINING_GAPS 1.1: R2D2_Slicer)
    SystemSpy = 8,      // System_Spy_Ability (GRC 2.3 / 2.3.1: planet visibility modifiers)
    ReducePrice = 9,    // Reduce_Production_Price_Ability (A2K_T01_BUILD_COST_RE 1.3)
    ReduceTime = 10,    // Reduce_Production_Time_Ability (same class family, the time tables)
    // galab (legacy docs/re/GALAB_ABILITIES_RE.md)
    RemoveCorruption = 11,     // Remove_Corruption_Ability (heroes; §1)
    PlanetDestruction = 12,    // Planet_Destruction_Ability (Death Star / Death Star II; §2)
    SiphonCredits = 13,        // Siphon_Credits_Ability (Han Solo, smugglers; §3)
    GalaxyWideUpgrade = 14,    // Galaxy_Wide_Upgrade_Ability (planet bonuses, PLANETS.XML; §4)
    ReduceTechPrice = 15,      // Reduce_Technology_Price_Ability (The Maw; §5)
    PoliticalTransition = 16,  // Political_Transition_Bonus_Ability (Tarkin; §6)
    NeutralizeHero = 17,       // Neutralize_Hero_Ability (bounty hunters; §7)
    HeroProtection = 18,       // Hero_Protection_Ability (Neutralization_Cost_Multiplier; §7)
    PoliticalProtection = 19,  // Political_Control_Protection_Ability (Tarkin; §6.1)
};

// mcx4 t09 (legacy docs/re/MCX4_T09_RE_ANSWERS.md Q6): the galaxy-map ability button kind of a type. The kinds are tested in
// the order 6, 1, 9, 2, 3, 4, 5, 7, 8, 10; the first whose Activated_*_Ability_Names list names one of the type's
// <Abilities> entries (TypeSpecial::ability_entry_names, case-insensitive) wins: 1 Slice, 2 Sabotage, 3 System_Spy,
// 4 Neutralize_Hero, 5 Siphon_Credits, 6 Destroy_Planet, 7 Corrupt_Planet, 8 Remove_Corruption, 9 Black_Market,
// 10 Hack_Super_Weapon. kind -1 = no button; `label` = the text key, one for every kind (#437, docs/re/GALACTIC_ABILITY_ROWS.md:
// 0x3d2020's labels; "" only for kind -1). Presentation only: no rule or AI reads it. [port] "applies to the planet" (0x2e6fe0 -> 0x37c430) is the name match alone.
struct ActivatedAbilitySlot {
    int32_t kind = -1;
    const char* label = "";
};

// AI_GALACTIC_TOKENS §9.4: one persisted tactical built object (PersistentTacticalBuiltObjectStruct, planet data D+0x10
// record, 0x18 bytes). Written by the tactical battle host (sim TacticalBattle: add at a pad's construction completion,
// remove at the child's death / sale, recreate at pad setup), filtered by the land results (ConflictManager), read by the
// galactic AI's contrast term (0x4b8000).
struct PersistedBuiltObject {
    uint32_t type = kNoIndex;            // +0x00 the FINISHED type (type index; the original keys by its name CRC)
    float x = 0.0f, y = 0.0f, z = 0.0f;  // +0x04 the finished object's position at creation (pad build point + 0.1 z)
    int32_t base_level = 0;              // +0x10 the pad's base level (map mini 0x0B, 0..5); saved, never read [M]
    int32_t owner = kNoPlayer;           // +0x14 the pad's owner at completion
};

// #459 (docs/re/HOLOCRON_SUMMARY_SORT.md "Key 8 and the Upgrades icons" [H]): one persistent upgrade object of a planet,
// a 16-byte record {type, owner, frame} of the vector at planet data +0xb8 / +0x20.
struct PersistedUpgradeObject {
    uint32_t type = kNoIndex;   // the DUMMY_UPGRADE type
    int32_t owner = kNoPlayer;  // the player whose production finished it
    int32_t frame = 0;          // the record's third field, read as the galactic frame of the add [L] (nothing reads it)
};

}  // namespace alamo::galactic
