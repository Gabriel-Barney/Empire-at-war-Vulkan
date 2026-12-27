// S10 "Battle transitions": the galactic auto-resolve (legacy docs/re/BATTLE_TRANSITIONS.md §4, AutoResolveClass).
//
// Pure computation on a prepared combatant list; the conflict manager (conflicts.hpp) builds the list from
// the galaxy and applies the result. Order of everything below = the list order given (defender units,
// attacker units, then the planet's base / starbase combatants: §5 item 2).
//
//   sides (§4.2)      A side takes the first player id it sees; a third player id is skipped (the original
//                     fails Add_Object with 0x80670001).
//   vectors (§4.3)    2 + K doubles per side: [0] land total, [1] space total, [2 + j] the AI contrast
//                     category j (ContrastTable row j). Every strength piece (the combatant's own P once,
//                     for a company / squadron its members' summed P) adds its float32 power to the FIRST
//                     category whose mask intersects the piece's CategoryMask and to the battle's total
//                     (space total in space, land total on land). #193: a combatant's Starting_Spawned_Units at its owner's tech level (falling back
//                     to lower levels) add count x P(member) pieces too (0x60b0d0 [H]). The weakest combatant
//                     (smallest own P, first wins) is tracked; Super flags. #2151: a carried company's stand-in
//                     (Cargo::stand_in) adds its P too and fires after its side's combatants.
//   degenerate (§4.3) space, no Super unit on either side and both space totals <= 0: the side with more
//                     combatants wins (tie: the side that is not the attacker), the loser retreats, nothing
//                     dies.
//   fire (§4.4.1)     each side fires once at a COPY of the other side's vector. #193 (0x60d2a0 [H]): each
//                     combatant fires exactly ONE shot, ArCombatant::shot (the first Starting_Spawned_Units
//                     entry at the P of one member, else its own type); per shot p, target j
//                     maximising (1 - ((R_j - p c_j) / max(R_j, p c_j))^2) x c_j (double, first max wins)
//                     over categories with R_j > 0 and c_j = contrast(piece type, row j) > 0. Unit strength
//                     bonus (MCX4_T09_RE_ANSWERS Q9): per firing side a 32-float table, cleared, entry k =
//                     max(0, factor - 1) over the side's combatants' (bit, factor) pairs; walking the piece's
//                     own CategoryMask bits upward, b := table[k] + 1 whenever table[k] > b (running compare,
//                     retail quirk); b != 0 -> p' = b p. d = p' c_j; a = min(d, R_j); R_j -= a; total -= a +
//                     (1 - a/d) p (p before the bonus). No target: total -= p'.
//   winner (§4.4.2)   a side facing an unanswerable Super retreats; a retreat flag -> the other side wins;
//                     else S = sum of the positive entries of each remaining vector; both > 0 and both AI:
//                     a non-Is_Playable side loses outright; else side 1 wins iff S0 <= S1, an exact tie
//                     (incl. both 0) goes to the attacker.
//   transports (4.4.4) space only, loser only: k = ground units carried in the loser's fleets (the port has no
//                     transport objects: each carried ground unit counts as one transport [port]); m =
//                     round((1 - AutoResolveTransportLosses) k), 0 when k = 1 or the loser is not playable;
//                     the first m heroes survive, then others while places are left (#2164); any survivor -> loser retreats.
//   budget (4.4.5)    budget = rem + (orig - rem)(1 - X) on the battle total, X = loser / winner attrition
//                     (retreat variants when a retreat is flagged); a non-playable loser gets 0; x the
//                     tactical multiplier when started from a tactical battle.
//   survival (4.4.6)  per side, side 0 then side 1 (0x60b930 [H], #193), until the list is empty: pick
//                     the first combatant that is or carries a named hero or has the always-die behaviour
//                     (0x5f), else index = synced RNG int(0, n - 1) (one draw per pick); loser Super units
//                     survive free unless the enemy has a Super-weapon killer. Losing planets forfeit
//                     their bases without charge (#1617). Winning starbases drop to the
//                     highest level whose P x allowance <= budget (destroyed if none), budget -= P(level);
//                     #193: before a starbase or unit test, budget -= the combatant's spawned pieces (floored at 0,
//                     whether it survives or not, 0x60a140 [H]);
//                     loser always-die units die; other units survive iff budget - cost x allowance > 0 and
//                     then pay budget -= cost (floored at 0) [M: charged only on survival]. A winner with no
//                     survivor and no transport (#2151) keeps its weakest combatant, but from the map not a base it
//                     cannot afford (#2164). Any loser survivor -> the loser retreats.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/core/sim_crc_fwd.hpp"
#include "alamo/core/sim_rng.hpp"

namespace alamo::galactic {

// AI contrast table: PGAICommands.lua Set_Contrast_Values (EnemyContrastTypes[k] = "<Category>",
// FriendlyContrastTypeNames / FriendlyContrastWeights). The original runs the Lua; the port reads the
// assignments from the script text [port] (same values for the shipped scripts).
struct ContrastRow {
    std::string enemy;        // EnemyContrastTypes[k] (category name)
    uint64_t enemy_mask = 0;  // GameObjectCategoryType mask of `enemy` (0 = unknown name)
    struct Entry {
        std::string name;     // category or type name
        uint64_t mask = 0;    // category mask (0 = not a category: matched by type name)
        float weight = 0.0f;
    };
    std::vector<Entry> friendly;  // list order
};

class ContrastTable {
public:
    std::vector<ContrastRow> rows;

    size_t size() const { return rows.size(); }
    // Weight of a piece (type name + CategoryMask) against row j: the first entry (list order) whose
    // category mask intersects `categories` or whose name equals `type_name` (case-insensitive); 0 if
    // none [M: WeightedTypeList lookup rule not traced].
    float contrast(size_t row, std::string_view type_name, uint64_t categories) const;
    // The AI PotentialPlan weight 0x5f1f90 (A2K_T02_RE_ANSWERS Q2(b), read from the disassembly) [H]: walking row j's
    // entries in order, a type-name entry equal to `type_name` returns its weight at once; otherwise every category
    // entry meeting `categories` counts as matched and, when its weight != 1.0, adds to a float sum and a count.
    // Result: sum / count when count > 0; else 1.0 if anything matched; else 0 (also for a missing row). [port] Used by
    // the AI solve only; auto-resolve keeps contrast() (its lookup was not traced).
    float ai_weight(size_t row, std::string_view type_name, uint64_t categories) const;
    // Parses the Set_Contrast_Values assignments out of PGAICommands.lua. `category_mask` resolves a
    // GameObjectCategoryType name (0 if unknown). False when no row was found.
    bool parse_lua(std::string_view source, const std::function<uint64_t(std::string_view)>& category_mask,
                   std::vector<std::string>* diagnostics = nullptr);
    void hash(StateHasher& h) const;
};

struct AutoResolveConstants {
    float attrition_allowance = 0.333333f;   // AutoResolveAttritionAllowanceFactor
    float transport_losses = 0.333333f;      // AutoResolveTransportLosses
    float loser_attrition = 0.80f;           // AutoResolveLoserAttrition
    float winner_attrition = 0.75f;          // AutoResolveWinnerAttrition
    float retreat_loser_attrition = 0.65f;   // RetreatAutoResolveLoserAttrition
    float retreat_winner_attrition = 0.50f;  // RetreatAutoResolveWinnerAttrition
    float tactical_multiplier = 0.85f;       // Auto_Resolve_Tactical_Multiplier
    float display_time = 0.01f;              // AutoResolveDisplayTime (seconds)
};

// One strength / firing piece of a combatant.
struct ArPiece {
    uint32_t type = 0xFFFFFFFFu;  // type index (contrast lookup by name)
    std::string_view name;        // type name (contrast lookup)
    uint64_t categories = 0;      // CategoryMask
    float power = 0.0f;           // count x AI_Combat_Power (float32)
};

// One starbase level a starbase combatant can fall back to (current level first, then lower ones).
struct ArStarbaseLevel {
    uint32_t type = 0xFFFFFFFFu;
    float power = 0.0f;
};

struct ArCombatant {
    int32_t owner = -1;
    std::vector<ArPiece> pieces;  // #193: the own piece (a type with members: their summed P and combined categories)
    // #193 (0x60b0d0 / 0x60a140 [H]): Starting_Spawned_Units at the owner's tech level, one count x P(member) piece per
    // entry: in the strength vector, and charged before an affordability test. A losing base skips that test.
    std::vector<ArPiece> spawned;
    // #193 (0x60d2a0 [H]): the combatant's one shot in the exchange of fire: the first spawned entry at the P of one
    // member, else the representative type (a type with members: their summed P and categories [M]).
    ArPiece shot;
    float own_power = 0.0f;       // P of the representative type (weakest-combatant key)
    bool hero = false;            // is or carries a named hero
    bool always_dies = false;     // behaviour 0x5f [L: meaning unknown; no port type sets it]
    bool super = false;           // first member / own type in category "Super"
    bool super_killer = false;    // a member type flagged as Super-weapon killer
    std::vector<ArStarbaseLevel> starbase;  // non-empty: the planet's starbase (space)
    // #558: the land planet combatant (BaseCombatantClass, docs/re/AUTORESOLVE_FIRE_AND_HANGARS.md). Its pieces are its
    // persisted tactical-built objects; it fires the first of them (none: no shot), is never the weakest, and survives iff
    // its side wins (0x60a140 [H]: the loser's planet is killed, the winner's kept, no budget either way).
    bool planet = false;
    // Unit_Strength_Category / Unit_Strength_Factor of the representative type's <Abilities> (0x374010): one
    // (category bit 0..31, factor) pair per set low bit of an ability whose mask and factor are both non-zero.
    std::vector<std::pair<uint8_t, float>> strength_bonus;
};

struct ArSideInfo {
    int32_t player = -1;
    bool ai = false;        // not Is_Human
    bool playable = true;   // faction Is_Playable
};

struct AutoResolveInput {
    bool space = true;
    int32_t attacker = -1;      // the Begin player (+0xc)
    int32_t retreating = -1;    // Set_Retreating before Begin/resolve (-1 = none)
    bool from_tactical = false;
    std::vector<ArCombatant> combatants;     // list order
    std::vector<ArSideInfo> players;         // side info by player (looked up by id; missing = AI, playable)
    // Space: ground units carried in fleets, per carrying player, list order: true = named hero.
    struct Cargo {
        int32_t owner = -1;
        bool hero = false;
        // #2151 (0x60c710, 0x60b0d0, 0x60d2a0 [H]): what the carried company adds to the strength and the exchange of
        // fire. No pieces: its transport stands in for it, and a TRANSPORT neither counts nor fires; or the battle was
        // resolved from inside, where no transports fight.
        ArCombatant stand_in{};
        // The stand-in's shot is a ground company's (type with Company_Units, 0x60ad90 [H]): without a target it comes off
        // the land total, not the space total.
        bool ground_shot = false;
    };
    std::vector<Cargo> cargo;
};

struct AutoResolveResult {
    bool valid = false;               // two sides found
    bool degenerate = false;
    int32_t winner = -1, loser = -1;
    int32_t retreating = -1;          // final retreating player (-1 none)
    std::vector<uint8_t> survives;    // per combatant
    std::vector<uint32_t> starbase_type;  // per combatant: surviving starbase type (0xFFFFFFFF = destroyed / n.a.)
    std::vector<uint8_t> cargo_survives;  // per cargo entry
    std::vector<double> vec[2];       // original vectors (side 0 / 1)
    std::vector<double> rem[2];       // after the exchange of fire
    double strength[2] = {0.0, 0.0};  // S0, S1
    double budget[2] = {0.0, 0.0};    // initial survival budgets
    int32_t side_player[2] = {-1, -1};
    uint32_t losses[2] = {0, 0};      // combatants destroyed per side
    uint32_t draws = 0;               // synced RNG draws made
    void hash(StateHasher& h) const;
};

AutoResolveResult auto_resolve(const AutoResolveInput& in, const ContrastTable& contrast, const AutoResolveConstants& k,
                               SimRng& rng);

}  // namespace alamo::galactic
