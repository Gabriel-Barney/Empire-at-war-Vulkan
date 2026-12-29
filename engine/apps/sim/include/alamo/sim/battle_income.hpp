#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace alamo::objects {
class GameObjectTypes;
}

namespace alamo::sim {

// mcx4 tac2 (tactical_battle_skirmish.cpp; MCX4_T09_RE_ANSWERS Q10 [H]): one Income_Stream_Mod_Ability of a type - the
// target stream's source type (Target_Stream_Source; 0xFFFFFFFF unresolved), Income_Multiplier m, Income_Additive_Value a,
// Interval_Multiplier im (validator 0x704880: <= 0 -> 1.0), its Stacking_Category, Affects_All_Allied_Sources and
// Reverse_Application_Logic.
struct IncomeModDef {
    uint32_t target_type = 0xFFFFFFFFu;
    float multiplier = 1.0f, additive = 0.0f, interval = 1.0f;
    int32_t category = 0;
    bool all_allied = false, reverse = false;
};
// A type's Income_Stream_Ability (value / interval 0 = none; after the validator 0x703d00 and the create 0x703990: split =
// Split_Income_With_Allies, mode 0 equal / 1 Split_Favors_Owner / 2 Full_Amount_To_Everyone, owner_share =
// Owner_Income_Percentage) and its Income_Stream_Mod_Abilities (XML order).
struct IncomeStreamDef {
    float value = 0.0f, interval = 0.0f;
    bool split = false;
    uint8_t mode = 0;
    float owner_share = 0.0f;
    std::vector<IncomeModDef> mods;
};

// #574 (BountyOnFactionAbilityClass, vtable 0x8c5818 [H]): one Bounty_On_Faction_Ability of a type - Bounty_Percentage_Amount
// (+0x178), Stacking_Category (+0x17c), Target_Faction_Names (+0x180, kept lower-cased: 0x6f1bc0 keys the per-player bounty
// object by the hash of the lower-cased name, so an unknown name simply never matches) and Apply_To_All_Allies (+0x198).
// The galactic bounty does not read it (A2M_R2_RE_B 2.3). Vanilla FoC: Underworld_Racketeering_Salvage_Effect (1.0, the
// Underworld's Racketeering corruption upgrade), Underworld_Planetary_Corruption_Bounty (1.2, a tactical upgrade) and
// NalHutta_Bounty (0.15, Nal Hutta's planet bonus).
struct BountyOnFactionDef {
    float percentage = 0.0f;
    int32_t category = 0;
    std::vector<std::string> factions;
    bool all_allies = false;
};

// --- skirmish income streams (tactical_battle_skirmish.cpp; MCX4_T09_RE_ANSWERS Q10 [H]); IncomeStreamDef: above ---
IncomeStreamDef parse_income_stream(const objects::GameObjectTypes& types, uint32_t type);
// One mod entry on a stream (apply 0x703fe0): the mod's category and its m - 1 / a / im - 1 values (0 = no entry).
struct IncomeModEntry {
    int32_t category = 0;
    float multiplier = 0.0f, additive = 0.0f, interval = 0.0f;
};
// The fold 0x33fb70 of one of a stream's maps: per stacking category the largest value, the category maxima summed in
// ascending category order. `pick` 0 multiplier, 1 additive, 2 interval. Entries with value 0 are not in the map.
float income_fold(std::span<const IncomeModEntry> entries, int pick);
// Per-frame pay 0x6951a0: ((M + 1) x base + A) / I / FPS, I = max(1.0, (1 + fold(interval)) x base interval) (0x694b30).
float income_stream_pay(float base_value, float base_interval, std::span<const IncomeModEntry> entries);
// The share of one recipient (ascending id order of `recipients`) of a stream of `owner` paying `pay` this frame: mode 2
// the whole pay; mode 1 the owner s = clamp(pay x owner_share, 0, pay), every other (pay - s) / N (N counts the owner);
// mode 0 pay / N. Shares <= 0 are not paid in mode 1 (returned as 0).
float income_share(uint8_t mode, float owner_share, int32_t owner, int32_t recipient, size_t recipients, float pay);
// #725 (0x3615d0 [H], every skirmish frame from 0x3639d0): GameConstants Multiplayer_Losing_Team_Bonus_Credit_Percentage.
// `players` are the playable players in index order with this frame's income-stream pay. They form groups: the first
// seeds A, a player allied with A[0] joins A, else B (seeded by the first such player, then its allies), else C. Nothing
// is paid unless A, B and C are all non-empty and every C member is allied with C[0] (two teams, or four or more
// alliances: no bonus), or when every group's sum S is 0. The top group (largest S) gets nothing; each other group G gets
// X = (S_top - S_G) x pct when `group_paid(G's first player)` (space: an ally of it owns a DUMMY_STAR_BASE object):
// all of X to a one-member group, else each member (S_G > 0 ? 1 - income / S_G : 1 / n) x X (these weights sum to n - 1,
// so a group of 3+ is paid more than X - retail's rule, kept). Returns (player, credits) in payment order, amounts > 0.
struct LosingTeamPlayer {
    int32_t player = -1;
    float income = 0.0f;
};
std::vector<std::pair<int32_t, float>> losing_team_bonus(std::span<const LosingTeamPlayer> players,
                                                         const std::function<bool(int32_t, int32_t)>& allied, float pct,
                                                         const std::function<bool(int32_t)>& group_paid);
// Apply 0x703fe0 / remove 0x7046e0: a mod of `mod_owner` modifies a stream of `stream_type` owned by `stream_owner` with
// recipients `recipients` when it targets that source type, the mod owner is one of the recipients, and either
// Affects_All_Allied_Sources is set or the two owners are the same.
bool income_mod_applies(const IncomeModDef& mod, uint32_t stream_type, int32_t stream_owner, int32_t mod_owner,
                        std::span<const int32_t> recipients);

// #574: a type's Bounty_On_Faction_Ability entries, <Abilities> order.
std::vector<BountyOnFactionDef> parse_bounty_on_faction(const objects::GameObjectTypes& types, uint32_t type);
// One entry of a per-player bounty object for one faction (0x6f1bc0: the holder ability's percentage in its category).
struct BountyEntry {
    int32_t category = 0;
    float value = 0.0f;
};
// 0x527260 [H]: per stacking category the largest value, the category maxima summed (0 without entries). [H] Its optional
// minimum / maximum (+0x38 / +0x3c, flags +0x40 / +0x41) are not modelled: 0x526f60 creates the node with both flags clear
// and nothing in the bounty path (0x6f1bc0 / 0x6f20b0) sets them.
float bounty_fold(std::span<const BountyEntry> entries);
// The credits of one payment: max(1, round(fold x bounty)) (0x22f9c0, half away from zero).
int32_t bounty_credits(float fold, float bounty);

}  // namespace alamo::sim
