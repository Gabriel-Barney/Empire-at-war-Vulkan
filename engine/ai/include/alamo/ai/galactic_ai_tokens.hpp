// Galactic AI: perception tokens read from the S3 GalacticSim (legacy docs/re/AI_GALACTIC_TOKENS.md, AI_GALACTIC_2 §4;
// roadmap A2 stage 2).
//
// Every leaf follows the recovered rule of its evaluator (planet 0x65f7b0, planet force 0x6dcb70, galactic
// player 0x66b9f0 / player 0x6e09c0, galactic game 0x66e380 / game 0x6e2170 / game force 0x6e3d40):
//   * Leaf caches [H] (AI_GALACTIC_TOKENS §9.9): one cache per token node = (AI player's perception system,
//     evaluator instance = target planet / player / game, token path); an entry is keyed by the parameter set only
//     (compared by value, order-free; Parameter_Category of the force leaves as its mask); Self is the system's player,
//     Target / Enemy / Human are NOT in the key, so the contrast helper 0x5f2430, the equations, the normalisers and the
//     Game.<side> sums share entries. Hit iff stamp != 0 and (forever or NOW <= stamp + L x 30); stored after every
//     success, never pruned. Fogged leaves are also recomputed and re-stamped by the visibility signal 0xE
//     (visibility_event: presence fold on owner changes, galaxy setup, landings; the two conflict starts).
//   * Fog [H]: AIUsesFogOfWarGalactic is False in the shipped GameConstants, so every fogged leaf is live,
//     *.TimeLastSeen* = 0 and AverageAgeOf*Intelligence = 0 (that token fails for a non-Self root).
//   * Unbound roots fail [H]: Variable_Human when no human exists, Variable_Enemy without an opponent.
//   * Paths the original does not register fail: Target.IsContestable / HasBuiltObject / Force / bare
//     EnemyForce / FriendlyForce / bare TimeLastSeen*, Target.Hints.<not in Galactic_Hints>, Game.ForceVisibility.
//   * Force sides [H]: Enemy = owner hostile to Self; Friendly = Self (or an ally: not hostile, not neutral);
//     unowned / neutral matches neither.
// PORT STAND-INS (marked [port] next to the code): the per-tech member lists (0x373e30) of fleet units, starbases and
// structures are the types' Starting_Spawned_Units_Tech_N lists (galactic_ai_member_force); the force leaves hold
// members only (galactic_ai_planet_force), the helper 0x5f2430 adds the matching structures' own AI_Combat_Power to every
// contrast row (galactic_ai_enemy_strength, with the 0x4b8000 persisted built objects); the structure mask +0x1658 is
// Garrison_Category, Capital when 0 (galactic_ai_structure_mask); Timeline is read live (retail: as of the common tick);
// black market = GalacticSim's item table (P4 ai); Hints = the Galactic_Hints defaults (no Markup_Filename
// file is read); island paths are hop-count shortest paths.
// Determinism: refresh(frame) runs once per frame on the sim thread (event stamps, neighbour lists);
// resolve() reads the sim and the leaf cache (mutex) and draws no RNG (Script_ references may, through
// their Lua; they run only from serial sim-thread callers).
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "alamo/ai/galactic_perception.hpp"
#include "alamo/ai/perception_equations.hpp"
#include "alamo/ai/story_perception.hpp"
#include "alamo/ai/pp_marshallers.hpp"  // PpContrastEntry and the shared contrast arithmetic
#include "alamo/core/galaxy.hpp"
#include "alamo/core/parallel.hpp"

namespace alamo {
class ByteReader;
class ByteWriter;
class StateHasher;
}  // namespace alamo
namespace alamo::galactic {
class GalacticSim;
class ConflictManager;
}  // namespace alamo::galactic
namespace alamo::objects {
class EnumConverter;
}

namespace alamo::ai {

// One (type, count) entry of a Starting_Spawned_Units_Tech_N list (the type's "per-tech members", AI_GALACTIC_TOKENS §2).
struct SpawnMember {
    uint32_t type = 0;
    int32_t count = 0;
};
// limit: retail A2F_RE_READS §2.1 (Starting_Spawned_Units_Tech_0..5, +0xAD0)
inline constexpr size_t kSpawnTechSlots = 6;  // Starting_Spawned_Units_Tech_0..5

// Per object type facts the galactic AI needs beyond galactic::TypeInfo (index = TypeIndex).
struct GalacticAiTypeInfo {
    std::vector<std::string> categories;  // CategoryMask tokens (upper-case)
    uint64_t category_mask = 0;           // GameObjectCategoryType bits of `categories` (filled from them)
    int32_t max_space_base = -1;          // planet types: Max_Space_Base (-1 = unknown -> 5)
    int32_t max_ground_base = -1;         // planet types: Max_Ground_Base (-1 = unknown -> 5)
    bool hero = false;
    bool transport = false;
    bool death_clone = false;  // IsDeathClone: never a task-force candidate [port]
    // A2 galactic (AI_GALACTIC_3):
    bool create_team = false;          // Create_Team (+0x67, §8): never a category-team candidate
    bool cinematic_only = false;       // Cinematic_Object_Only (+0x21, §8)
    bool transport_behavior = false;   // a TRANSPORT behaviour (behaviour 5: company transports, IG-2000): not buildable
    bool generic_hero = false;         // Is_Generic_Hero (+0x14, §2.1)
    bool special_weapon_space = false; // Is_Special_Weapon_In_Space (+0x1E, §2.1)
    bool lobbing_superweapon = false;  // LOBBING_SUPERWEAPON (0x37) in the Land behaviour set (0x370320(type, 0x37, 1))
    // Structure mask +0x1658: Garrison_Category (a company: its members' OR, OBJECT_TYPES §6.2), else
    // Space_Or_Garrison_Category [port: the original keeps the tag written last]; 0 = unset (galactic_ai_structure_mask
    // reads it as Capital).
    uint64_t garrison_mask = 0;
    std::string lua_script;            // Lua_Script (the per-object / type script name, §2.1)
    bool script_on_type = false;       // Execute_Script_On_Type (the type-level script instance exists, §2.1)
    uint32_t representative = 0xFFFFFFFFu;  // first Company_Units member, else first Squadron_Units member (0x6c00c0)
    bool retains_residual_influence = true;  // P4 ai: planet types' Planet_Retains_Residual_Influence (+0xBA, default true)
    // STRATEGIC_GAPS §1.1 / §1.2 / §1.5 [H]:
    bool squadron_member = false;  // flag +0x29: listed in some type's Squadron_Units (0x377500)
    bool company_member = false;   // flag +0x2A: listed in some type's Company_Units
    uint8_t dummy_base = 0;        // behaviour 0x5C DUMMY_STAR_BASE or 0x5B DUMMY_GROUND_BASE (generic base-level type)
    bool super_category = false;   // CategoryMask contains "Super" (0x375270: never MagicPlan-spawned)
    // A non-empty Space_Model_Name (+0x200, after variant inheritance): the type has a space model (0x3729f0(T, 2) is
    // type +0x2a8, loaded from that name; [port] a non-empty name counts as a loaded model). A named hero with one is never
    // MagicPlan-spawned (rule f of 0x726010, legacy docs/re/BKG1_RE_ANSWERS.md §2.1).
    bool space_model = false;
    // A squadron's Hyperspace (+0x24): the last resolved Squadron_Units member's flag (0x377500 step 4, OBJECT_TYPES §6.2
    // [H]), 0 / 1; -1 = not a squadron (or no member resolved): the type's own Hyperspace. Rule k of 0x726010 reads it.
    // [port] gal::TypeInfo::hyperspace keeps the squadron's own tag (false in FoC data, no squadron sets it).
    int8_t squadron_hyperspace = -1;
    bool unit_ai = false;          // a UNIT_AI behaviour (object-removal survival feed filter, 0x3a8380)
    bool stealth_company = false;  // Is_Stealth_Company (+0x2B): AI delivery path class 5 (REMAINING_GAPS §6.2)
    uint32_t company_first = 0xFFFFFFFFu;  // first Company_Units member (survival leader substitution, §1.1)
    bool company_first_create_team = false;  // ... and that member has Create_Team (then no substitution)
    // Starting_Spawned_Units_Tech_0..5 (list order, repeated tags appended): the "per-tech members" a fleet unit, starbase or
    // ground structure adds to the force totals (AI_GALACTIC_TOKENS §2; 0x373f40 / 0x373e30 / 0x373d30).
    std::array<std::vector<SpawnMember>, kSpawnTechSlots> spawn_tech;
    // planet types' Potential_Indigenous_Power ("Type, power" entries, repeated tags appended; type +0x20C8, 0x18-byte
    // entries: type +8, power +0x10), read by Target.HasIndigenousUnits (AI_GALACTIC_TOKENS §1). `count` = the power.
    std::vector<SpawnMember> indigenous_power;
    // (terrain, restrictions, population: GalacticSim's A2 galactic queries / TypeInfo)
    bool has_category(std::string_view c) const;
};

// GameObjectCategoryType name -> bits; 0 if unknown. `categories` = the loaded enum (GameObjectTypes::enums(), so a mod's
// renumbered / renamed categories resolve as the game resolves them); null = the vanilla FoC table (objects::EnumRegistry
// fallback); a discarded converter converts nothing (0, OBJECT_TYPES §9.1). Vanilla data loads an enum equal to
// that table.
uint64_t ai_category_bit(std::string_view name, const objects::EnumConverter* categories = nullptr);
// Fills category_mask of every entry from its category names (same enum rule).
void fill_category_masks(std::vector<GalacticAiTypeInfo>& types, const objects::EnumConverter* categories = nullptr);
// The structure mask the force leaves test (A2I_TOKENS_RE §2.1 / §2.4) [H]: the type's +0x1658, or the Capital mask when
// that is 0 (Capital from `categories`, as ai_category_bit).
uint64_t galactic_ai_structure_mask(std::span<const GalacticAiTypeInfo> types, uint32_t type,
                                   const objects::EnumConverter* categories = nullptr);

inline constexpr uint64_t kAllCategories = ~uint64_t{0};

// The per-tech members of one TYPE held by `owner` (AI_GALACTIC_TOKENS §2 "per-tech members": 0x373f40 count /
// 0x373e30 type / 0x373d30 count, tech = the owner's tech level +0x84): Σ AI_Combat_Power x count over the members
// whose category mask meets `mask`. Never the type's own power.
//   [H] the list is the type's Starting_Spawned_Units_Tech_N (type +0xAD0 + 0x18 x N, A2F_RE_READS §2); the member's
//   own mask +0x1648 is tested. `exact` = false (planet-level leaves): the slot is the highest N <= the tech level with
//   entries (0x373f40 / 0x373e30 / 0x373d30); `exact` = true (player-level tokens 0x66b1c0 / 0x6682c0): list N only.
double galactic_ai_member_force(const galactic::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                uint32_t type, int32_t owner, uint64_t mask, bool exact = false);

// Target.<side>.{Space,Ground}TotalUnnormalized of `planet` for Self = `self` (PlanetForce 0x6dbd50 / 0x6d95d0,
// AI_GALACTIC_TOKENS §2; side = Enemy (hostile to Self) or Friendly (Self or a non-neutral ally)), category `mask`
// (kAllCategories = no Parameter_Category):
//   * space: per orbiting, non-moving fleet of that side, per unit: its type's power if its mask meets `mask`, plus
//     its per-tech members; if the planet's owner is on that side: the starbase's per-tech members with its owner's
//     tech (NOT its own power), plus the own power of ground structures with Is_Special_Weapon_In_Space (+0x1E), then of
//     every orbital structure (DUMMY_ORBITAL_STRUCTURE, no +0x1E test), each when `mask` meets the structure mask
//     +0x1658 (galactic_ai_structure_mask: Capital when 0) (A2I_TOKENS_RE §2.1);
//   * ground: per surface unit of that side, its type's power if its mask meets `mask`; if the planet's owner is on
//     that side: the per-tech members of every ground structure (orbital ones skipped) with the structure owner's tech
//     (NOT their own power); for Enemy with a total > 0, + the planet type's Potential_Indigenous_Power (+0x20C8) entries
//     affiliated with a player hostile to Self (mcx8 t08).
// `categories`: the enum that resolves the Capital default (galactic_ai_structure_mask).
double galactic_ai_planet_force(const galactic::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                PlanetIndex planet, int32_t self, bool enemy, bool space, uint64_t mask,
                                const objects::EnumConverter* categories = nullptr);
// The enemy strength at `planet` for AI player `self` (the perception helper 0x5f2430, AI_GALACTIC_TOKENS §9.2 [H]): the
// Enemy leaf above (members only) with the effective mask (`mask`, or every bit for 0), plus, when the planet is NOT held by
// `self` or an ally (0x4ad9f0: owner set, relation Self / Ally, control > 0; pirates, neutral and unowned planets pass), the
// own AI_Combat_Power of every structure whose category mask meets the effective mask: space = the planet's starbase type,
// ground = each ground structure (D+0x158; the port's orbital structures skipped). So a typed row gets it too (every shipped starbase is Capital: the Capital row).
// Ground also adds 0x4b8000: the AI_Combat_Power of every persisted tactical built object of the planet
// (PlanetState::built_objects, §9.4) whose type's category mask meets the effective mask, summed in float.
// q6 t18 (§9.6 / §9.9): with `leaves` set, the leaf part is read through that resolver's leaf cache
// (GalacticSimTokenResolver::enemy_force: the same entries the equations use, up to 15 s old); null = computed live.
class GalacticSimTokenResolver;
double galactic_ai_enemy_strength(const galactic::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                  PlanetIndex planet, int32_t self, bool space, uint64_t mask,
                                  const objects::EnumConverter* categories = nullptr,
                                  const GalacticSimTokenResolver* leaves = nullptr);
// the hull fraction 0x396df0 a PotentialPlan's P = AI_Combat_Power x hull uses (A2K_T02_RE_ANSWERS Q2(b)) [H]:
// health / the type's Tactical_Health; 1.0 when the type has no maximum or the stored health is not > 0 ([port] an
// untyped store keeps health 0).
double galactic_ai_hull_fraction(float health, float max_health);
// a2m t09 (legacy docs/re/A2M_T08_T10_T14_RE.md t08) [H]: the AI clock leaves. spf = FrameSynchronizer +0x24 = 1.0f / (float)FPS, a
// float (0.033333335f). Game.Age (0x6e1f20) = (double)frame x (double)spf, one double multiply.
// TimeSinceCorruptionChange (0x65f110) = (double)(float)((float)(uint32)(frame - stamp) x spf): the 32-bit difference is
// converted as an unsigned value to float, multiplied in float, then widened. TimeSinceConversion / GroundConflict /
// SpaceConflict (0x65f0c0 / 0x65f160 / 0x65f1b0) = (double)1e18f for a stamp < 0, else (double)(int32)(frame - stamp) x
// (double)spf. Off by one frame against frame / 30 at threshold crossings (Age > 120 first holds at frame 3600).
inline constexpr float kAiSecondsPerFrame = 1.0f / 30.0f;
double galactic_ai_game_age(int32_t frame);
double galactic_ai_time_since_corruption_change(int32_t frame, int32_t stamp);
double galactic_ai_time_since_stamp(int32_t frame, int32_t stamp);
// One entry of the PotentialPlan Contrast requirement list (0x5f1990); the shape tactical shares (pp_marshallers.hpp).
using GalacticContrastEntry = PpContrastEntry;
// 0x5f1990 (AI_GALACTIC_TOKENS §9.2 layer order, AI_GALACTIC_2 Contrast Setup A) [H]: entry 0 = the ground total (0x5f2430
// flag 1, mask 0), entry 1 = the space total (flag 0), then one row per `row_masks` entry for ground, then one per entry for
// space, each = galactic_ai_enemy_strength(row mask) x `scale`, or 0 when its layer total is <= 0. The totals are unscaled.
std::vector<GalacticContrastEntry> galactic_ai_contrast_list(const galactic::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                                             PlanetIndex planet, int32_t self, std::span<const uint64_t> row_masks,
                                                             double scale, const objects::EnumConverter* categories = nullptr,
                                                             const GalacticSimTokenResolver* leaves = nullptr);
// The contrast marshaller's arithmetic (AI_GALACTIC_TOKENS §9.8, AI_GALACTIC_2 Contrast) [H], shared with tactical since
// ref5 t05 (pp_marshallers.hpp pp_contrast_*; the rules are in their comments):
// - 0x5f1990 typed-row scale.
inline double galactic_contrast_scale(float max_contrast_scale, float failure_adjust, float multiplier) {
    return pp_contrast_scale(max_contrast_scale, failure_adjust, multiplier);
}
// - 0x72ac70 satisfied test, in float.
inline bool galactic_contrast_layer_satisfied(std::span<const GalacticContrastEntry> entries, std::span<const double> remaining,
                                              bool space, float tolerance) {
    return pp_contrast_layer_satisfied(entries, remaining, space, tolerance);
}
// - 0x72b940 "still allowed" rule after v <= 0: an open untyped total of a layer the candidate covers.
inline bool galactic_contrast_total_open(std::span<const GalacticContrastEntry> entries, std::span<const double> remaining,
                                         bool covers_space, bool covers_ground) {
    return pp_contrast_total_open(entries, remaining, covers_space, covers_ground);
}
// - 0x72b940 gate: the "still allowed" checks run only when the plan-wide flag 0x140b3a528 (every active layer satisfied,
//   0x6bff00) is set and the candidate has a non-escort team (rec+0xB0), or 0x140b3a529 and an escort team (rec+0xB1);
//   otherwise v <= 0 is a veto.
constexpr bool galactic_contrast_gate(bool main_met, bool escort_met, bool non_escort, bool escort) {
    return (main_met && non_escort) || (escort_met && escort);
}
// - The escort flag 0x140b3a529 (§9.10 [H]): galactic Setup A empties the escort target list and clears 0x140b3a525, so
//   Setup C and every commit recompute (0x6bff00 / 0x6c4b20) find an empty escort remaining list, which always passes:
//   the flag is 1 from Setup C to the end of every non-IgnoreTarget solve, whatever the main contrast. IgnoreTarget plans
//   skip Setup C and the commit recompute returns early, so both flags stay 0.
constexpr bool galactic_escort_met(bool ignore_target) { return !ignore_target; }
// - Place 0x729830, first pass (§9.10, AI_GALACTIC_2 §1.4 corrected): a non-escort slot is skipped when 0x528 && !0x529,
//   an escort slot when 0x529 && !0x528. The second pass ignores the flags.
constexpr bool galactic_place_skip(bool main_met, bool escort_met, bool escort_slot) {
    return escort_slot ? (escort_met && !main_met) : (main_met && !escort_met);
}

// The galactic AI's planning-side buildability: GalacticSim::buildable (cost, queue kind, GalacticSim::build_check =
// 0x2804d0 in the STRATEGIC_GAPS §1.3 order, no credits).
bool galactic_ai_can_build(const galactic::GalacticSim& sim, int32_t player, uint32_t type, PlanetIndex planet);
// Player-level test (0x2ac320 / affiliation + tech, not production-disabled): the type could be built somewhere by
// this player.
bool galactic_ai_player_can_build(const galactic::GalacticSim& sim, int32_t player, uint32_t type);

// AI path class of a produced unit's delivery (ProductionBehaviorClass 0x6955a0 / 0x695c90 from the build market
// 0x53cd60, REMAINING_GAPS §6.2 [H readers]): 5 (Reachability::Any) for an Is_Stealth_Company type [M meaning: the
// path ignores enemy-held / neutral planets], else 3 (Enemy_Undefended) with the task flag +0xDA, else 2
// (Enemy_Destination).
int galactic_ai_delivery_mode(bool stealth_company, bool task_flag_da);
// The market's path test from `from` in that AI mode (vfunc +0x28) [port]: the reachability flood ai_reach_flood
// (ai_free_store_path.hpp) from `from` with the corrected AI request flags of the mode (FIXPASS_GALACTIC §1.4); every
// mode used here has flag 4, so a reached planet that is not a transit planet is accepted but not expanded. Danger =
// `dangerous` (the AI's Is_Planet_Dangerous; null = none). Result[p] != 0 = reachable; all 0 for a bad source.
std::vector<uint8_t> galactic_ai_delivery_flood(const galactic::GalacticSim& sim, int32_t owner, PlanetIndex from, int mode,
                                                const galactic::Bitset* dangerous = nullptr);

// Snapshot of a GalacticSim for the S2 perception (owners, starbases, units by layer). `ai_uses_fog_galactic` =
// GameConstants AIUsesFogOfWarGalactic (shipped False: every AI sees every planet live). With it on, each AI player's
// remembered owner / space / ground values refresh only while its GRC 2 presence level (GalacticSim::visibility_sources
// .presence, the signal 0xE value) covers the leaf mask (GalacticSnapshot::visibility, kVisMask*). The local player's
// folded visibility mask fills ownership_visible (bit 0x1) and local_orbit_visible (bit 0x10).
GalacticSnapshot snapshot_from_sim(const galactic::GalacticSim& sim, bool ai_uses_fog_galactic = false);

class GalacticSimTokenResolver final : public TokenResolver {
public:
    // The AI build task of a planet's AIPlanetBuildQueue (0x559b40(planet +0xD0, queue) +0x18) as BudgetFractionToBuild
    // 0x667120 reads it (A2H_GALACTIC_AI_RE §2 step 4).
    struct QueueTask {
        enum class Kind : uint8_t {
            None,            // no task: the token returns 0
            Ended,           // ended (+0xA8), not reclaimed: the entry is ignored
            EndedReclaimed,  // ended and taken by the PAYG reclaim (+0xD9): the token returns 0
            Live,            // a running task: its goal's budget entry below
        };
        Kind kind = Kind::None;
        bool budget = false;  // the goal has a BudgetedGoalStruct (else alloc = a = c = h = 0)
        float alloc = 0.0f, a = 0.0f, c = 0.0f, h = 0.0f;  // +0x2C, +0x38, +0x3C, +0x30
    };
    struct Hooks {
        // Variable_<root>.ActiveGoals (0x6e0490, A2H_GALACTIC_AI_RE §1, A2I_TOKENS_RE §3.3): `category` = the one
        // Parameter_Category name (the build-time converted AIGoalCategoryType literal); out = the size of the root
        // player's active-set vector of the category with that name's value (0 when none). false (the token fails) for a
        // name the definitions lack or a player without a galactic AI.
        std::function<bool(int32_t player, std::string_view category, int32_t& out)> active_goals;
        bool story_campaign = false;                          // Game.IsStoryCampaign
        // Only the sim thread calls the host. Worker-side leaf evaluation reads this frame's snapshot.
        std::function<StoryPerception(uint32_t)> story_perception;
        StoryPerception story;
        void refresh_story(uint32_t frame) {
            story = story_perception ? story_perception(frame) : StoryPerception::at(frame);
        }
        // #244 Hints.X (HintPerceptualEvaluator 0x6dee80): false = `player`'s faction has no markup file, so the planet
        // evaluator 0x65f7b0 never registered Hints and the token fails [M]. Else true, with `out` = the value the file
        // gives `hint` (upper-cased) at `planet`, left at the Galactic_Hints default when it gives none. Null = defaults.
        std::function<bool(int32_t player, int32_t planet, std::string_view hint, double& out)> hint;
        // Apply_Markup accumulator of `player`'s AI target for `planet` (+0x80).
        std::function<double(int32_t player, int32_t planet)> markup;
        // AI CreditsUnnormalized: the galactic budget total (false = no galactic AI for that player).
        std::function<bool(int32_t player, double& out)> ai_credits;
        // BudgetFractionToBuild's rate and pool (0x667120 step 5): `category` "" = budget +0x68 and the player's credits;
        // else the category's income rate I (+0x50) and pool P (+0x4C), 0 / 0 for a name without a budget entry.
        // false = no goal system (the token fails).
        std::function<bool(int32_t player, std::string_view category, float& rate, float& pool)> budget;
        // The AI build task of `planet`'s queue `queue` (0 ground, 1 space) for BudgetFractionToBuild (null = None).
        std::function<QueueTask(int32_t player, int32_t planet, uint32_t queue)> queue_task;
        // AI difficulty index (0 Easy, 1 Normal, 2 Hard; -1 = no AI system).
        std::function<int32_t(int32_t player)> difficulty;
        // Script_<name>.Evaluate (AI_GALACTIC_2 §4.4); null = fails.
        std::function<bool(const EvalContext&, std::string_view name, std::span<const Param>, double&)> script;
        // StoryTrigger{Parameter_Name}: the AI story flag of (`player`, name, `location`), never cleared; null = 0.
        // `location` = -1 (target none) on a player root (0x6e08e0), the planet's game object id on a planet root
        // (0x65eb10; STORYB_T10_TRIGGER_AI §3.2).
        std::function<bool(int32_t player, std::string_view name, int32_t location)> story_flag;
        // mcx8 t07 Game.InterventionsEnabled (0x6e1fb0, AI_GALACTIC_TOKENS §4): 1.0 unless the campaign started with
        // changed advanced game options (settings flag 0x20) and random events off (flag 0x10).
        bool interventions_enabled = true;
        // q6 t03 BudgetAllocation (AI_GALACTIC_TOKENS §8.3): the normalised weight (+0x3C) of `player`'s budget category
        // `key` (an AIGoalCategoryType value), 0.0 for a key the budget does not hold; false = no goal system (fails).
        std::function<bool(int32_t player, int32_t key, double& out)> budget_weight;
        // AIGoalCategoryType name -> value (the Parameter_Category enum of BudgetAllocation); -1 = unknown.
        std::function<int32_t(std::string_view name)> goal_category;
    };
    GalacticSimTokenResolver(const galactic::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types, Hooks hooks);
    ~GalacticSimTokenResolver() override;

    // Once per frame before evaluating: event stamps (signals 0x12 / 0x14 / 0x1A, corruption), neighbour lists.
    // `logic_frame` = the global logic frame (FrameSynchronizer +0, the host frame; it keeps counting while a battle
    // runs), the clock of the player TimeSince*er tokens; < 0 = `frame`. The player conflict stamps (signals 0x11 /
    // 0x13 of AI_GALACTIC_TOKENS §8.2) are taken after it by observe_conflicts.
    void refresh(int32_t frame, int64_t logic_frame = -1, const ParallelFor& pf = serial_for);
    void set_hooks(Hooks hooks) {
        hooks_ = std::move(hooks);
        hooks_.refresh_story(static_cast<uint32_t>(logic_frame_));
        ++epoch_;
    }
    // The loaded GameObjectCategoryType enum for Parameter_Category masks and the Capital default (null = vanilla table).
    void set_category_enum(const objects::EnumConverter* categories);
    void clear_cache();
    // #635: while one lives, this thread's leaf-cache hits are not counted (cache_hits): the batched goal values, whose
    // hit pattern depends on the fan-out. The cache contents are what the serial evaluation leaves.
    class Uncounted {
    public:
        Uncounted();
        ~Uncounted();
        Uncounted(const Uncounted&) = delete;
        Uncounted& operator=(const Uncounted&) = delete;

    private:
        bool prev_;
    };
    // While one lives on a thread, it records whether every token that thread resolves comes from the leaf cache (a hit,
    // or a miss computed and stored). Each cached token is its handler's tail call, so its value is the entry's, and an
    // entry stays as it is until the frame or epoch() changes: such an evaluation gives the same value again until then.
    // A token computed live (no cache row) clears it.
    class CachedProbe {
    public:
        CachedProbe();
        ~CachedProbe();
        CachedProbe(const CachedProbe&) = delete;
        CachedProbe& operator=(const CachedProbe&) = delete;
        bool all_cached() const { return all_; }

    private:
        bool* prev_;
        bool all_ = true;
    };
    // While one lives on the sim thread, leaf-cache and FunctionMemo lookups skip per-shard locks unless a
    // ParallelGuard is active inside it. Never construct on a worker thread.
    class SerialGuard {
    public:
        explicit SerialGuard(const GalacticSimTokenResolver& r) : r_(r) { ++r_.cache_.serial_depth; }
        ~SerialGuard() { --r_.cache_.serial_depth; }
        SerialGuard(const SerialGuard&) = delete;
        SerialGuard& operator=(const SerialGuard&) = delete;

    private:
        const GalacticSimTokenResolver& r_;
    };
    // While one lives around a ParallelFor fan-out, per-shard locking is forced on even inside a SerialGuard.
    class ParallelGuard {
    public:
        explicit ParallelGuard(const GalacticSimTokenResolver& r) : r_(r) { r_.enter_parallel(); }
        ~ParallelGuard() { r_.leave_parallel(); }
        ParallelGuard(const ParallelGuard&) = delete;
        ParallelGuard& operator=(const ParallelGuard&) = delete;

    private:
        const GalacticSimTokenResolver& r_;
    };
    void enter_parallel() const noexcept { ++cache_.parallel_depth; }
    void leave_parallel() const noexcept { --cache_.parallel_depth; }
    bool function_memo_active() const noexcept { return fmemo_.on; }
    // Changes whenever leaf-cache entries can change other than by a miss: refresh (frame, visibility recomputes, conflict
    // stamps), clear_cache, read, the hooks or the category table.
    uint64_t epoch() const { return epoch_; }

    // q6 t03 (AI_GALACTIC_TOKENS §8.2): one pass of the 0x11 / 0x13 listener 0x66d490 over the conflict manager's state
    // since the last pass, stamping `now` (the global logic frame). The port has no planet signal, so it reads the
    // manager after its service (T5, before the AI's T7):
    //   * 0x11 (space conflict head started or dropped): a space record that became the active conflict through the state
    //     machine (Idle -> Decide; a story-linked battle bypasses it and is not stamped), and every space log entry that
    //     was not such an observed start: a drop (how 0, validation failure: the original sends 0x11 before the head goes)
    //     or a conflict that started and ended inside one service (AI vs AI auto-resolve, a refused battle start).
    //   * 0x13 (land auto-resolve began, AutoResolveClass vf3): an active land record in AutoRunning, and a land
    //     auto-resolve log entry (how 1) of a record not seen in that state or in a tactical battle (the tactical HUD's
    //     auto-resolve, BT §4.5, does not run vf3) [M].
    // Per stamped record: a player whose id is the defender gets the defender stamp, else the attacker the attacker stamp.
    // [port] Active kind while not InBattle: the space head unless a space entry was logged in this pass or the space queue
    // is empty (the service runs the space head first); a cancelled-by-transfer drop (on_service_tail) is not told apart
    // from a validation drop and stamps too.
    //   q6 t18 (§9.9): the same pass raises the conflict visibility signals 0xE: space conflict state 4 -> mask 0x70, land
    //   conflict state -1 -> mask 0x180, for the record's attacker when it has an AI system (visibility_event).
    void observe_conflicts(const galactic::ConflictManager& conflicts, int32_t now);
    // Frame stamps of `player` (-1 = never): 0 space defender, 1 space attacker, 2 ground defender, 3 ground attacker.
    int32_t player_stamp(int which, int32_t player) const;

    // q6 t18 (AI_GALACTIC_TOKENS §9.9 [H]): visibility signal 0xE of `planet` for `player` (an AI player's perception
    // system) carrying `mask`. Every fogged leaf node of that planet's evaluators (the planet's own, then FriendlyForce, then
    // EnemyForce, each in token-table order [M]) with leaf mask M: if (mask & M) == M -> recompute every entry and set
    // visible; else if visible -> recompute and clear visible; else nothing. A node with more than 100 entries is not
    // recomputed. Recompute = the leaf's computation with Self = `player` and the entry's own parameters; a success
    // overwrites the value and re-stamps it with NOW (a failure leaves the entry). refresh() raises it for the presence
    // fold (GalacticSim visibility presence level) of every AI player at the first refresh (galaxy setup), on every planet
    // owner change, and for the owner of every unit new on a planet's surface (a landing [M: also a surface spawn]).
    void visibility_event(PlanetIndex planet, int32_t player, uint32_t mask);
    // The perception leaf Target.EnemyForce.<Space|Ground>TotalUnnormalized of `planet` for AI player `self` through the leaf
    // cache, as 0x5f2430 binds it (§9.6): mask 0 = no parameter, else Parameter_Category = mask. False when it fails.
    bool enemy_force(int32_t self, PlanetIndex planet, bool space, uint64_t mask, double& out) const;
    // Entries currently cached (tests / diagnostics) and the visible flags (bits = the fogged leaf masks M) of a node set.
    size_t cache_size() const;
    uint32_t visible_flags(PlanetIndex planet, int32_t player) const;

    bool resolve(const EvalContext& ctx, const TokenRef& token, double& out) const override;
    // While a function memo is on (a FindTarget batch's fan-out, a serial evaluation): a function marked in
    // `random_free` keeps its value per (function, self, target, enemy, human, location) when every token under it was
    // a leaf-cache row or frame-stable (CachedProbe), and gives it back to later evaluations; a counted one is credited
    // the cache hits re-evaluating it would count.
    bool evaluate_function(const EvalContext& ctx, uint32_t ref, FunctionRun run, void* state, double& out) const override;
    // Evaluates `equation` of `set` with automatic frame-guarded function and top-level memoization (used by
    // EvaluatePerception in story/AI Lua).
    EvalResult evaluate_equation(const EquationSet& set, uint32_t equation, const EvalContext& ctx) const override;
    // A run of Target / Location Type.IsType terms (Thrawn's Revenge: up to 363 in one equation) answered from a count per
    // planet type built once for the run: the first term is resolved as usual (its failure, its probe), then each of
    // the others adds 1.0 when it names the planet's type, 0.0 otherwise, in the same order of additions.
    bool resolve_sum(const EvalContext& ctx, const TokenRun& run, double& out, size_t& failed) const override;
    void function_memo_on(std::span<const uint8_t> random_free) { fmemo_.random_free = random_free; fmemo_.on = true; }
    void function_memo_off() { fmemo_.on = false; }
    void function_memo_clear() const;
    // Checks (frame, epoch, galaxy_meta_gen); clears FunctionMemo if anything changed. Returns the number of such clears:
    // a memo kept elsewhere under the same guard is stale when it differs from the number it was filled at (several
    // callers sync, so only one of them sees the change itself). Serial sim-thread callers only.
    uint64_t sync_function_memo() const;
    // the number of a leaf parameter key: equal for equal keys, in this resolver (0 = the empty key); the leaf index's part
    uint32_t params_id(std::string_view key) const;
    bool implements(Root root, std::span<const TokenId> path, const TokenTable& tokens) const override;
    // mcx0 t05 (docs/MODS.md "AI token coverage"): the token path registry. path_registered: the root-relative, upper-case
    // path ("ENEMYFORCE.SPACETOTAL", "HOMEPLANET.TYPE.TOKEN") is one a handler evaluates on that root; implements() and
    // the load report's ai.token_coverage use it (no sim needed). registered_paths: every listed path (player paths
    // under Root::Self, target / force paths under Root::Target).
    static bool path_registered(Root root, std::string_view path);
    static std::vector<std::pair<Root, std::string>> registered_paths();
    // ref6 t03 (tests): the fogged leaves of the token spec table - the Target-relative path ("ENEMYFORCE.SPACETOTAL"), the
    // cache key its leaf stores under and the fog mask M - and whether the leaf cache holds an entry of (leaf, inst, self).
    struct FoggedLeaf {
        std::string path, key;
        uint32_t mask = 0;
    };
    static std::vector<FoggedLeaf> fogged_leaves();
    bool cache_holds(std::string_view leaf, int32_t inst, int32_t self) const;
    // Tests only: runs the handler chain for `path` (no parameters) and says whether some branch took it, whatever the
    // value. It evaluates the token, so it may fill the leaf cache: never call it on a resolver a session uses.
    bool dispatches(const EvalContext& ctx, Root root, std::string_view path) const;
    bool resolve_script(const EvalContext& ctx, std::string_view name, std::span<const Param> params,
                        double& out) const override;

    uint64_t cache_hits() const;

    // N1 save / load (version 4): frame, the per-planet event stamps and last-seen values, the leaf cache (key order; key
    // = leaf, instance, system player, parameter key, and every entry keeps its parameters for the 0xE recompute, each
    // with its converted enum value since version 4: a version-3 image loads with those 0), the
    // hit counter, the logic frame, the per-player conflict stamps, the conflict observer (log position, active record),
    // the visible flags and the last seen surface units. read() accepts versions 4 and 3 only, like the other AI chunks
    // (the version 1 / 2 images were dropped in cu6; the 2026-11-05 kGoalsVersion 2 -> 3 bump had already made saves of
    // that time unloadable). The neighbour lists are rebuilt from the sim (static map data). read() fails (unchanged)
    // unless the saved planet count is 0 (never refreshed) or the sim's.
    // A load is a restore: it raises no visibility signal (the original refreshes every object at a load) [port].
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);
    // the CRC of the saved state (GalacticAiWorld::hash adds it last): the fields write() saves after the version,
    // through the same list (visit_saved), the hit counter left out, except that each leaf-cache entry is hashed as the
    // digest of its saved bytes (a fresh StateHasher over them), not the bytes: Thrawn's Revenge keeps ~80k entries,
    // ~33 MB of bytes, too much to stream at a checkpoint. #152: the digest is kept (Entry::crc_digest, rebuilt only
    // when the entry is stored again); hash_full formats every entry again (the reference the tests compare it with).
    void hash(StateHasher& h) const;
    void hash_full(StateHasher& h) const;
    // Builds the digests of the entries stored since the last call on `pf`, so hash() only streams them (Thrawn's
    // Revenge: ~12k entries stored between two 64-tick checkpoints, ~10 ms built at once). The world calls it every
    // frame, which spreads the work over the ticks. Optional; same bytes either way.
    void prepare_hash(const ParallelFor& pf, bool rebuild_dense = true) const;

    // One token node's cache entry key (§9.9): the node = (leaf, inst, self), the entry = the parameter set.
    // The order of the cache (and so of the save and the hash): (leaf_hash, leaf, inst, self, params_hash, params). The
    // hashes are of the strings' bytes (FNV-1a; the empty parameter set is 0), so the order depends on the content only
    // and a node's entries stay together; most compares end on an integer instead of a shared key prefix (Thrawn's
    // Revenge: tens of thousands of entries, thousands stored a tick).
    struct CacheKey {
        std::string leaf;  // root kind + leaf path
        int32_t inst = -1;  // evaluator instance: planet index (Target / Location roots), player id, -1 = Game
        int32_t self = -1;  // the perception system's AI player (Self)
        std::string params;  // canonical parameter set (sorted; see param key rules in the .cpp)
        uint64_t leaf_hash = 0;    // text_hash(leaf): set by rehash()
        uint64_t params_hash = 0;  // text_hash(params), 0 for none: set by rehash()
        static uint64_t text_hash(std::string_view s) {
            if (s.empty()) return 0;
            uint64_t x = 1469598103934665603ull;
            for (const char c : s) x = (x ^ static_cast<uint8_t>(c)) * 1099511628211ull;
            return x == 0 ? 1 : x;
        }
        void rehash() {
            leaf_hash = text_hash(leaf);
            params_hash = text_hash(params);
        }
        friend bool operator==(const CacheKey& a, const CacheKey& b) {
            return a.leaf == b.leaf && a.inst == b.inst && a.self == b.self && a.params == b.params;
        }
    };
    struct CacheLess {
        bool operator()(const CacheKey& a, const CacheKey& b) const {
            if (a.leaf_hash != b.leaf_hash) return a.leaf_hash < b.leaf_hash;
            if (const int c = a.leaf.compare(b.leaf); c != 0) return c < 0;
            if (a.inst != b.inst) return a.inst < b.inst;
            if (a.self != b.self) return a.self < b.self;
            if (a.params_hash != b.params_hash) return a.params_hash < b.params_hash;
            return a.params.compare(b.params) < 0;
        }
    };

    struct Impl;  // evaluation helpers (galactic_ai_tokens_impl.hpp)

private:
    friend struct Impl;
    bool resolve_token(const EvalContext& ctx, const TokenRef& token, double& out) const;  // resolve() without the probe
    template <class W, bool kEntryDigests = false>
    void visit_saved(W& w) const;  // galactic_ai_save.cpp
    void build_neighbours();  // planet evaluator neighbour lists (0x661da0)
    const galactic::GalacticSim* sim_;
    std::span<const GalacticAiTypeInfo> types_;
    Hooks hooks_;
    const objects::EnumConverter* categories_ = nullptr;
    int32_t frame_ = 0;
    int32_t logic_frame_ = 0;  // global logic frame of the last refresh (TimeSince*er clock)
    // q6 t03 per player conflict stamps (GalacticPlayer evaluator +0xA8 / +0xB0 / +0xAC / +0xB4; -1 = never): index 0 space
    // defender, 1 space attacker, 2 ground defender, 3 ground attacker. One set for every AI player's evaluators (they all
    // hear the same planet signals, §8.2 "Scope") [M: an evaluator created later has missed earlier events; not modelled].
    std::array<std::vector<int32_t>, 4> player_stamps_;
    struct ObservedConflict {  // the conflict observer's view of the active conflict
        bool valid = false;
        uint8_t kind = 0;  // galactic::ConflictKind
        uint32_t planet = 0xFFFFFFFFu;
        int32_t attacker = -1, defender = -1;
        bool linked = false, space_stamped = false, ground_stamped = false, in_battle = false;
    };
    ObservedConflict active_;
    static constexpr uint32_t kLogUnseen = 0xFFFFFFFFu;  // no pass yet since a version-1 load: re-synchronise
    uint32_t conflict_log_seen_ = 0;                     // conflict log entries already observed
    void stamp_players(bool space, int32_t attacker, int32_t defender, int32_t now);
    // per planet event stamps (frames, -1 = never): space conflict, ground conflict, conversion, corruption change
    std::vector<int32_t> stamp_space_, stamp_ground_, stamp_conversion_, stamp_corruption_;
    std::vector<int32_t> last_owner_;
    std::vector<int8_t> last_corruption_;
    std::vector<uint8_t> last_battle_;
    std::vector<std::vector<uint32_t>> neighbours_;  // planet evaluator list (self excluded), planet order
    // q6 t18 visibility signal 0xE state: per player, per planet, the visible flags of the fogged leaf nodes (bit M set =
    // the nodes with leaf mask M are visible; every fogged mask is one bit, and nodes with the same mask hear the same
    // events, so one word holds them all); and per planet the ObjectIds of the surface units seen at the last refresh
    // (sorted), from which landings are found.
    std::vector<std::vector<uint32_t>> visible_;
    std::vector<std::vector<int32_t>> last_surface_;
    void visibility_event_body(PlanetIndex planet, int32_t player, uint32_t mask);
    void refresh_visibility_batch(std::span<const size_t> active_players,
                                  const std::vector<std::vector<PlanetIndex>>& per_player,
                                  const ParallelFor& pf);
    struct Entry {
        double value = 0.0;
        int32_t stamp = 0;
        std::vector<Param> params;  // the bindings copy (0x64c840): what the 0xE recompute evaluates with
        uint32_t param_uid = 0;     // transient AST param span uid for O(1) param_resolved_memo hits (never saved/hashed)
        // #152: the digest of this entry's saved bytes (key + fields), valid when crc_ready. Every store goes through
        // store(), which clears it; not saved (a loaded entry starts without one).
        uint64_t crc_digest = 0;
        uint32_t chunk_idx = 0xFFFFFFFFu;  // owning DigestChunk in CacheShard::chunks when chunks_valid
        uint16_t slot_idx = 0xFFFFu;       // position in chunks[chunk_idx].digests when that chunk is valid
        bool crc_ready = false;
        void store(double v, int32_t frame) {
            value = v;
            stamp = frame;
            crc_ready = false;
        }
    };
    static uint64_t entry_digest(const CacheKey& k, const Entry& e);  // the digest of the entry's saved bytes
    static void build_crc_digest(const CacheKey& k, Entry& e);          // Entry::crc_digest, crc_ready
    struct FunctionMemo {  // evaluate_function's values: not saved, not hashed (a value it gives equals a re-evaluation)
        bool on = false;
        std::span<const uint8_t> random_free;  // per equation: 1 = no '#' / Script_ in it or the functions it calls
        struct Key {
            uint32_t ref = 0;
            int32_t self = -1, target = -1, enemy = -1, human = -1, location = -1;
            friend bool operator==(const Key&, const Key&) = default;
        };
        struct KeyHash {
            size_t operator()(const Key& k) const noexcept {
                uint64_t h = (static_cast<uint64_t>(k.ref) << 32) ^ static_cast<uint32_t>(k.target);
                h ^= (static_cast<uint64_t>(static_cast<uint32_t>(k.self)) << 32) | static_cast<uint32_t>(k.enemy);
                h ^= ((static_cast<uint64_t>(static_cast<uint32_t>(k.human)) << 32) | static_cast<uint32_t>(k.location)) *
                     0x9E3779B97F4A7C15ull;
                h ^= h >> 30;
                h *= 0xBF58476D1CE4E5B9ull;
                h ^= h >> 27;
                h *= 0x94D049BB133111EBull;
                return static_cast<size_t>(h ^ (h >> 31));
            }
        };
        struct Kept {
            double value = 0.0;
            uint64_t leaves = 0;  // its top-level cached leaf reads: the hits a re-evaluation counts (hits_)
        };
        static constexpr size_t kMemoShards = 64;  // limit: guard (64-way hash shard for FunctionMemo)
        struct Shard {
            std::shared_mutex mu;
            std::unordered_map<Key, Kept, KeyHash> map;
        };
        std::array<Shard, kMemoShards> shards;
        std::atomic<uint64_t> nonempty_mask{0};
        // Lazy auto-built random_free / script_free table & frame/galaxy guard for evaluate_equation().
        const EquationSet* auto_set = nullptr;
        size_t auto_set_size = 0;
        std::vector<uint8_t> auto_random_free;
        int64_t guard_frame = -1;
        uint64_t guard_epoch = ~uint64_t{0};
        uint64_t guard_meta_gen = ~uint64_t{0};
        uint64_t guard_clears = 0;
        // Per-frame read-through caches for O(N^3) connectivity, BFS islands, and planet_income_preview.
        // Cleared in function_memo_clear() whenever (frame, epoch, galaxy_meta_gen) advances.
        struct IslandsData {
            std::vector<int32_t> sizes;
            std::vector<uint8_t> connects, largest;
        };
        std::shared_mutex graph_mu;
        std::unordered_map<uint64_t, std::vector<double>> connectivity_cache;
        std::unordered_map<int32_t, IslandsData> islands_cache;
        std::vector<float> planet_income_cache;
        std::vector<uint8_t> planet_income_ready;
        bool planet_income_dirty = false;
        std::vector<std::vector<PlanetIndex>> owned_planets;
        uint32_t total_planets = 0;
        std::atomic<bool> owned_planets_ready{false};
        // Per-frame read-through summary of single-owner planet forces (exact bit-for-bit order with galactic_ai_planet_force).
        // Guarded by (frame, store_stamp, meta_gen, force_gen, categories) so refresh()/visibility_event(), lua.eval_perc, and
        // parallel AI passes all share it safely.
        struct PlanetForceSummary {
            int32_t space_owner = -1;       // -1 none, >= 0 single owner, -2 multi-owner fallback
            int32_t ground_owner = -1;      // -1 none, >= 0 single owner, -2 multi-owner fallback
            int32_t space_fleet_owner = -1; // -1 none, >= 0 single owner, -2 multi-owner fallback
            int32_t surface_owner = -1;     // -1 none, >= 0 single owner, -2 multi-owner fallback
            double space_power = 0.0;
            double ground_power = 0.0;
            uint8_t ready = 0;
        };
        std::shared_mutex force_mu;
        int64_t force_frame = -1;
        uint64_t force_store_stamp = ~uint64_t{0};
        uint64_t force_meta_gen = ~uint64_t{0};
        uint64_t force_gen = ~uint64_t{0};
        const objects::EnumConverter* force_categories = nullptr;
        std::vector<PlanetForceSummary> planet_force_cache;
    };
    mutable FunctionMemo fmemo_;
    void ensure_auto_random_free(const EquationSet& set) const;
public:
    using LeafCache = std::map<CacheKey, Entry, CacheLess>;  // sp4a: transparent lookups (CacheLess)

private:
    static constexpr size_t kCacheShards = 64;  // limit: guard (top-6-bit leaf_hash partition; preserves exact CacheLess order)
    static size_t shard_of(uint64_t leaf_hash) noexcept { return static_cast<size_t>(leaf_hash >> 58); }
    static size_t index_shard_of(size_t h) noexcept { return (static_cast<uint64_t>(h) >> 58) & (kCacheShards - 1); }
    struct CacheShard {
        std::mutex mu;
        LeafCache entries;
        // Entries stored or inserted since the last CRC digest build (possibly duplicated); under mu.
        std::vector<std::pair<const CacheKey*, Entry*>> dirty;
        // Chunked dense arrays of this shard's entry digests in exact CacheLess order (only chunks touched by
        // inserts are re-walked; value updates write in O(1) via Entry::chunk_idx / slot_idx).
        struct DigestChunk {
            LeafCache::iterator first;
            std::vector<uint64_t> digests;
            bool valid = false;
        };
        std::vector<DigestChunk> chunks;
        bool chunks_valid = false;
        bool any_chunk_dirty = false;
        void patch_digest(const Entry& e) {
            if (chunks_valid && e.chunk_idx < chunks.size()) {
                DigestChunk& ch = chunks[e.chunk_idx];
                if (ch.valid && e.slot_idx < ch.digests.size()) ch.digests[e.slot_idx] = e.crc_digest;
            }
        }
        void reset_chunks() {
            chunks.clear();
            chunks_valid = false;
            any_chunk_dirty = false;
        }
    };
    static void note_inserted(CacheShard& csh, LeafCache::iterator it) {
        if (!csh.chunks_valid) return;
        if (csh.chunks.empty()) {
            csh.chunks.push_back(CacheShard::DigestChunk{it, {}, false});
            it->second.chunk_idx = 0;
            csh.any_chunk_dirty = true;
            return;
        }
        if (it == csh.entries.begin()) {
            csh.chunks[0].first = it;
            csh.chunks[0].valid = false;
            it->second.chunk_idx = 0;
            csh.any_chunk_dirty = true;
            return;
        }
        const uint32_t ci = std::prev(it)->second.chunk_idx;
        if (ci < csh.chunks.size()) {
            it->second.chunk_idx = ci;
            csh.chunks[ci].valid = false;
            csh.any_chunk_dirty = true;
        } else {
            csh.chunks_valid = false;
        }
    }
    static void rebuild_shard_chunks(CacheShard& sh);
    // [port] every node of shards by (leaf, instance, Self, the parameter key's number), sharded 64-way by hash
    // so parallel fan-outs never contend on one global mutex. Lock order: index[i].mu -> shards[c].mu.
    struct LeafIndexKey {
        std::string_view leaf;
        int32_t inst = -1;
        int32_t self = -1;
        uint32_t params = 0;
        bool operator==(const LeafIndexKey& o) const noexcept {
            return params == o.params && inst == o.inst && self == o.self && leaf == o.leaf;
        }
    };
    struct LeafIndexHash {
        size_t operator()(const LeafIndexKey& k) const noexcept {
            const std::string_view s = k.leaf;
            const auto load8 = [](const char* p) noexcept {
                uint64_t v;
                std::memcpy(&v, p, 8);
                return v;
            };
            uint64_t h = 1469598103934665603ull ^ s.size();
            if (s.size() >= 8) {
                h = (h ^ load8(s.data())) * 0x9E3779B97F4A7C15ull;
                h = (h ^ load8(s.data() + s.size() - 8)) * 0xC2B2AE3D27D4EB4Full;
            } else {
                uint64_t v = 0;
                for (size_t i = 0; i < s.size(); ++i) v |= static_cast<uint64_t>(static_cast<uint8_t>(s[i])) << (8 * i);
                h = (h ^ v) * 0x9E3779B97F4A7C15ull;
            }
            h ^= (static_cast<uint64_t>(static_cast<uint32_t>(k.inst)) << 32) | static_cast<uint32_t>(k.self);
            h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
            h ^= static_cast<uint64_t>(k.params);
            h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
            return static_cast<size_t>(h ^ (h >> 31));
        }
    };
    struct LeafIndexMap {
        struct Slot {
            size_t hash = 0;
            LeafCache::value_type* node = nullptr;
            LeafIndexKey key{};
        };
        std::vector<Slot> slots;
        size_t count = 0;

        void clear() {
            slots.clear();
            count = 0;
        }
        LeafCache::value_type* find(const LeafIndexKey& k, size_t h) const noexcept {
            if (slots.empty()) return nullptr;
            const size_t mask = slots.size() - 1;
            size_t i = h & mask;
            for (;;) {
                const Slot& s = slots[i];
                if (!s.node) return nullptr;
                if (s.hash == h && s.key == k) return s.node;
                i = (i + 1) & mask;
            }
        }
        void emplace(const LeafIndexKey& k, size_t h, LeafCache::value_type* node) {
            if (slots.empty() || (count + 1) * 2 > slots.size()) grow();
            const size_t mask = slots.size() - 1;
            size_t i = h & mask;
            for (;;) {
                Slot& s = slots[i];
                if (!s.node) {
                    s.hash = h;
                    s.node = node;
                    s.key = k;
                    ++count;
                    return;
                }
                if (s.hash == h && s.key == k) return;
                i = (i + 1) & mask;
            }
        }
        void grow() {
            const size_t next_cap = slots.empty() ? 16u : slots.size() * 2u;
            std::vector<Slot> next(next_cap);
            const size_t mask = next_cap - 1;
            for (const Slot& s : slots) {
                if (!s.node) continue;
                size_t i = s.hash & mask;
                while (next[i].node) i = (i + 1) & mask;
                next[i] = s;
            }
            slots = std::move(next);
        }
    };
    struct IndexShard {
        std::shared_mutex mu;
        LeafIndexMap map;
    };
    struct ParamMemo;
    uint64_t direct_param_set_id() const noexcept;
    struct LeafStore {
        LeafStore();
        ~LeafStore();
        LeafStore(const LeafStore&) = delete;
        LeafStore& operator=(const LeafStore&) = delete;
        std::array<CacheShard, kCacheShards> shards;
        std::array<IndexShard, kCacheShards> index;
        uint32_t serial_depth = 0;
        uint32_t parallel_depth = 0;
        std::vector<std::pair<const CacheKey*, Entry*>> prepare_dirty;
        std::unique_ptr<ParamMemo> param_memo;
        bool locking_needed() const noexcept { return parallel_depth != 0 || serial_depth == 0; }
    };
    mutable LeafStore cache_;
    void index_all();  // cache_.index from cache_.shards (read())
    // counted callers are serial: an atomic so a counted hit takes no exclusive lock (relaxed: the order is theirs)
    mutable std::atomic<uint64_t> hits_{0};
    uint64_t epoch_ = 0;  // epoch()
};

}  // namespace alamo::ai
