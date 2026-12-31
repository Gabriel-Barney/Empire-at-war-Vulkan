// Pure value types and enums for galactic conflicts (split from conflicts.hpp to avoid pulling in campaign.hpp).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "alamo/core/galaxy.hpp"
#include "alamo/galactic/galactic_ids.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo::galactic {

using objects::ObjectHandle;
class GalacticSim;

// ---- records ---------------------------------------------------------------------------------------------------
enum class ConflictKind : uint8_t { Land = 1, Space = 2 };
enum class BattleChoice : uint8_t { Pending = 0, Fight = 1, AutoResolve = 2, Retreat = 3 };
enum class ConflictState : int8_t {
    Idle = -1, Vote = 0, StartBattle = 3, Decide = 4, Dialog = 5, AutoSetup = 6, AutoRunning = 7, InBattle = 10
};
// VictoryType values (BT §2.5, enum table 0x341ff0).
enum VictoryType : uint8_t {
    kVictoryAllDestroyed = 0x0b, kVictoryAllRetreated = 0x0c, kVictoryRogueBaseDestroyed = 0x0d,
    kVictoryEnemyBaseDestroyed = 0x0e, kVictoryStarbaseDestroyed = 0x0f, kVictoryStory = 0x10,
};

struct ConflictInfo {  // ConflictInfoStruct (0x58 bytes)
    ConflictKind kind = ConflictKind::Space;
    PlanetIndex planet = kInvalidPlanet;
    int32_t attacker = kNoPlayer, defender = kNoPlayer;
    std::vector<ObjectHandle> units;  // land: the invading units (+0x10)
    std::string map;                  // explicit tactical map (+0x30)
};

struct BattleForces {
    int32_t player = kNoPlayer;
    std::vector<ObjectHandle> start;    // GOM+0x498: placed at battle start
    std::vector<ObjectHandle> reserve;  // GOM+0x4d8: reinforcement pool
    // #754 (legacy MCX4_T11_T12_RE_ANSWERS B2 note steps 1 / 3 [H], ConflictConfig::attach_to_flagship): space - each
    // fleet content whose type has Attach_To_Flagship_During_Space_Battle, with its flagship (add_flagship_contents), a
    // ship that starts the battle; the battle keeps it inside.
    // Saved with the pending request (conflict save v7, #758).
    struct FlagshipContent {
        ObjectHandle unit;      // the fleet content (FoC: a hero team)
        ObjectHandle flagship;  // in `start`
    };
    std::vector<FlagshipContent> flagship_contents;
};
struct BattleRequest {
    ConflictInfo info;
    std::string map;                    // map name ("Data\Art\Maps\" is the loader's prefix)
    int32_t base_level = 0;             // starbase level (space) / ground-base level (land)
    std::vector<BattleForces> forces;   // defender first, then attacker
    ObjectHandle starbase;              // space: the planet's starbase (owned by a participant), else null
    std::vector<ObjectHandle> structures;  // space: planet's orbitals, land: defender's ground structures
    bool land_base_destruction_forces_retreat = false;
    bool space_station_destruction_forces_retreat = false;
    // story t10 (REMAINING_GAPS §3.1 item 4, [M] global 0x140b155d8): a linked battle (LINK_TACTICAL / corruption
    // mission record): the branched-map discard also keeps attacker-owned objects (Kessel UM01's jailed UMP_TYBER_ZANN).
    bool linked = false;
    // q6 (AI_GALACTIC_TOKENS §9.4 gate condition 3): a sandbox story-linked battle (start_linked with Reward_Param8), the
    // one battle in which the original's conflict state GOM+0x618 is 9 (set by 0x28f590): nothing built there is
    // persisted, nothing destroyed or sold there is removed from the planet's records.
    bool sandbox = false;
    // ui5 t10 (legacy docs/re/UI.md §5.1 "Which dialog"): a STORY_LOAD_TACTICAL_MAP + SET_TACTICAL_MAP override replaced `map` (the
    // retail "story map" flag 0x140a61d3b): the battle-load screen is the Mission pair. Presentation only: not hashed; saved
    // with the battle in flight ("battles" chunk v5, #51 t04).
    bool story_map = false;
    // #1886 (story sweep): explicit tactical plots file for start_map_battle; empty in live play and saves.
    std::string plots_file;
};
struct BattleResult {
    int32_t winner = kNoPlayer;
    uint8_t victory = kVictoryAllDestroyed;
    int32_t retreated = kNoPlayer;      // the player the retreat coordinator reports
    std::vector<ObjectHandle> destroyed;  // galactic objects whose tactical counterparts all died
    // companies that came out with members lost - (galactic object, the surviving member types)
    std::vector<std::pair<ObjectHandle, std::vector<uint32_t>>> survivors;
    bool starbase_destroyed = false;
    std::vector<ObjectHandle> landed;  // land: the companies in orbit that came down to fight (0x2bc6a0, 0x2b5fe0)
};

struct ConflictLogEntry {
    uint64_t tick = 0;          // conflict-service tick
    int32_t galactic_frame = 0;
    ConflictKind kind = ConflictKind::Space;
    PlanetIndex planet = kInvalidPlanet;
    int32_t attacker = kNoPlayer, defender = kNoPlayer;
    uint8_t how = 0;            // 0 dropped, 1 auto-resolved, 2 tactical battle
    int32_t winner = kNoPlayer, loser = kNoPlayer, retreating = kNoPlayer;
    uint32_t attacker_losses = 0, defender_losses = 0;
    // #1150 (player +0x454 [H]: zeroed at the auto-resolve start 0x60cc13, added to by the death handler 0x392600's
    // payouts): the bounty credits pay_auto_resolve_bounty paid the attacker / defender in this auto-resolve, before
    // Credit_Multiplier. The battle-end dialog's "Salvage collected". Presentation; not saved, not hashed.
    int64_t attacker_bounty = 0, defender_bounty = 0;
    // #2156: every loss of an auto-resolve a human player was in, as (owner, type) in removal order. The battle-end
    // dialog's lists. Presentation; not saved, not hashed.
    std::vector<std::pair<int32_t, uint32_t>> losses;
    uint32_t rng_draws = 0;
    std::string map;            // tactical battles
    std::string text(const GalacticSim& sim) const;
};

// LINK_TACTICAL Reward_Param12 (BT §2.9.1 / §2.9.6, GOM+0x61c): applied at the end of a story-linked battle that a human
// player won. None (0) = no resolution (the corruption mission's record, [port]; an unknown keyword is DestroyAi).
enum class LinkedResolution : uint8_t { None = 0, RetreatPlayer = 1, RetreatAi = 2, DestroyAi = 3 };

struct ConflictConfig {
    BattleChoice human_choice = BattleChoice::AutoResolve;  // headless answer to the pending-battle choice
    bool fight_ai_battles = false;  // [port test option] AI vs AI conflicts are fought too
    // #472 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md t14 [H]): the game option "never" sets the no-auto-resolve flag the story
    // lock sets (0x2b9a11), which only skips the overrun check. Inert in FoC (Overrun_Auto_Resolve_Multiple 0). Retail does
    // not save it (the options record is only in the replay header); [port] alamo_game's save carries the options (#914).
    bool overrun_check = true;
    // #467 (docs/re/GAMEPLAY_OPTIONS_AND_MOUSE.md t09 [H]): the profile's IDC_AUTORESOLVE (byte 0x140a7c46f, 0x2b9ab6 /
    // 0x2b8222): a conflict the local player is in goes straight to the auto-resolve state, without the prompt. Retail's
    // test ignores the story lock; the port keeps the lock as a guard [port] until a playtest settles it (#467 "open").
    bool always_auto_resolve = false;
    // #754 (#710): space battles carry each side's Attach_To_Flagship_During_Space_Battle fleet contents
    // (BattleForces::flagship_contents) inside the fleet lead. On since #759 (retail's behaviour); off keeps them out of
    // the battle (the port's behaviour before #710).
    bool attach_to_flagship = true;
};

using ReportLoss = std::function<void(int32_t owner, uint32_t type)>;

}  // namespace alamo::galactic
