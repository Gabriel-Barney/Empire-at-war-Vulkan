// Playtest 2 t13 / #1150: the figures of IDD_BATTLE_END_DIALOG (a played battle's end and the local player's galactic
// auto-resolve): each side's losses and the combat efficiency, and the salvage line's visibility. Display-only: pure
// functions of the destroyed units; nothing here touches the sim state, the RNG or the credits, so the per-tick CRC and
// the goldens are unchanged. Render-free (alamo_game_core).
//
// Retail (docs/re/PLAYTEST3_UI_ANSWERS.md §1 [H], #1150):
//   * battle time   a played battle shows its elapsed time; every auto-resolve shows 00:00:00 (0x89cca..0x89d18 zero it).
//                   The host sets it (BattleEndInfo::battle_seconds).
//   * salvage       IDC_STATIC_BOUNTY shows the bounty credits actually paid to the local player in that battle (player
//                   +0x454, added to by the death handler 0x392600's payouts only; the host reads them from the sim). It
//                   is shown iff that amount > 0 or the local faction has Benefits_From_Corruption (0x895c5..0x895dd):
//                   battle_end_bounty_shown.
//   * efficiency    0x8a0e6 / 0x8b345..0x8b424: each side's destroyed units with a Score_Cost_Credits (+0x878) > 0, valued by combat power
//                   (0x370e60: AI_Combat_Power, +0xdf0). Yours = 100 x enemy lost / both lost, clamped 0..100 and rounded
//                   floor(x + 0.5); nothing lost on either side: 0, win or loss. The enemy's = 100 - yours. The
//                   conflict-wide factor 0x28aaf0 multiplies both sides and cancels. [port] A tactical holder's power is
//                   scaled by its live member fraction there; the port values each destroyed record at its type's full power.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/data/game_database.hpp"
#include "alamo/galactic/bounty.hpp"
#include "alamo/objects/game_object_types.hpp"

namespace alamo::game {

// a2m r2: the bounty rule lives in the galactic sim (galactic/bounty.hpp), which now also pays it for galactic
// auto-resolve kills; the results screen shows the same values.
using galactic::BountyTable;
using galactic::bounty_of;
using galactic::load_bounty_table;
using galactic::type_bounty;

// One unit of the auto-resolve's forces (recorded when it started; `destroyed` evaluated after it ended).
struct ArUnitRecord {
    int32_t owner = -1;
    bool destroyed = false;
    int64_t cost = 0;    // Score_Cost_Credits (0: not listed / valued, as the original skips such types)
    float power = 0.0f;  // #1150: the type's AI_Combat_Power
};

struct ArSummary {
    uint32_t units_total = 0, units_lost[2] = {0, 0};  // [0] = local player, [1] = the other side
    int64_t loss_value[2] = {0, 0};   // credit value of the destroyed units with cost > 0: [0] yours, [1] the enemy's
    double power_lost[2] = {0.0, 0.0};  // #1150: combat power of the destroyed units with cost > 0
    int32_t efficiency[2] = {0, 0};   // percent: [0] yours, [1] the enemy's
};

ArSummary summarize_auto_resolve(std::span<const ArUnitRecord> units, int32_t local_player);
// #1150 (0x895c5..0x895dd [H]): the salvage line's value, or -1 (hidden): shown iff collected > 0 or the local faction
// has Benefits_From_Corruption.
int64_t battle_end_bounty_shown(int64_t collected, bool benefits_from_corruption);

// Playtest QA D1 / V1: one battle's dead units (sim::TacticalBattle::unit_losses; owner / type pairs here so this stays
// sim-free). Built per battle: nothing carries over from the attract demo or an earlier battle, and the final tick's deaths
// count.
struct BattleLossRecord {
    int32_t owner = -1;
    uint32_t type = 0;
};
// #1818 (0x88fe0, 0x8c550 [H]): the results screen's loss lists. A type without a Score_Cost_Credits is not listed. The rest
// are counted by display name, in name order; named heroes go to the portrait line and get no row.
struct LostType {
    int64_t score_cost = 0;
    bool named_hero = false;
    std::u32string name;
};
struct LossRow {
    uint32_t type = 0;  // the first lost type with this name
    uint32_t count = 0;
};
struct LossList {
    std::vector<LossRow> units, heroes;
};
// [0] = the local player's, [1] = every other owner's.
std::array<LossList, 2> list_battle_losses(std::span<const BattleLossRecord> dead, int32_t local_player,
                                           const std::function<LostType(uint32_t)>& describe);
// #2044: what the tactical battle-end screen reads from the ended battle (CampaignBattles::last_battle_end and
// last_battle_losses, the galaxy's factions / heroes), captured from the session: inline by the host, on the SimOwner
// for dedicated play (LiveBattleEndSnapshot::facts).
struct BattleEndFacts {
    bool valid = false;  // last_battle_end().valid
    int32_t winner = -1, attacker = -1, defender = -1;
    uint32_t frames = 0;
    int64_t local_bounty = 0;           // bounty_of(local player)
    std::string music_faction;          // the loser's faction on a local win, the winner's on a loss (0x28f250)
    std::vector<BattleLossRecord> losses;
    bool local_benefits_from_corruption = false;
};
// t41: the campaign score's kills / losses of one battle, from the same records, so the final tick's deaths count (the battle
// is gone by the time the host could read that tick's death events). Kills = every other player's dead units, as
// CombatSystem::is_enemy treats any two different players in a battle.
struct BattleKillCount {
    uint32_t kills = 0, losses = 0;
};
BattleKillCount count_battle_kills(std::span<const BattleLossRecord> dead, int32_t local_player);

}  // namespace alamo::game
