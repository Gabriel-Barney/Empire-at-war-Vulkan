#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/events.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/sim_crc_fwd.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/galactic/fleet_path.hpp"
#include "alamo/galactic/galactic_events.hpp"
#include "alamo/galactic/galactic_parts.hpp"  // #829 domain parts
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/galactic/planet_graph.hpp"
#include "alamo/galactic/special_systems.hpp"  // P4 sim
#include "alamo/galactic/victory_rules.hpp"    // q6 t21
#include "alamo/galactic/visibility.hpp"       // GRC 2
#include "alamo/objects/object_store.hpp"

namespace alamo::data {
class GameDatabase;
struct CampaignDef;
}

namespace alamo::galactic {

using objects::ObjectHandle;
using commands::RejectReason;

inline constexpr int32_t kNoPlayer = -1;
inline constexpr uint32_t kNoFleet = 0xFFFFFFFFu;

enum QueueKind : uint8_t { kGroundQueue = 0, kSpaceQueue = 1 };
// Income breakdown entry kinds (GE 1.4 step 3). Ability entries (Planet_Income_Bonus_Ability,
// Income_Stream_* [L]) use kIncomeAbility and carry an expiry frame.
enum IncomeKind : uint8_t { kIncomeBase = 0, kIncomeForce = 1, kIncomePolitical = 2, kIncomeTrade = 3, kIncomeAbility = 4 };

// ---- setup ------------------------------------------------------------------------------------------------
struct PlayerSetup {
    uint32_t faction = kNoIndex;
    bool human = false;               // Is_Human (+0x62)
    bool ai = false;                  // has an AI system (+0x360)
    uint32_t difficulty = kNoIndex;   // AI difficulty adjustment; kNoIndex = all-1.0
    float credits = 0.0f;             // Starting_Credits (set directly, not through Add_Credits) [L]
    int32_t tech_level = 1;           // Starting_Tech_Level
    int32_t max_tech_level = 5;       // Max_Tech_Level (P +0x88); 5 when the campaign names none [L: MP_Default_Max_Tech_Level]
    PlanetIndex home = kInvalidPlanet;  // Home_Location (GRC 1.4: the local player's home is revealed at start)
    bool named = false;  // the campaign names the faction (the others are inert players; read by AI-vs-AI hosts)
};
struct StartingForce {
    int32_t player = kNoPlayer;
    PlanetIndex planet = kInvalidPlanet;
    uint32_t type = kNoIndex;
};
struct GalacticSetup {
    GalaxyMap map;                       // planet rows (<Locations> order) + routes
    std::vector<uint32_t> planet_type;   // per row: TypeIndex of the planet; kNoIndex = no planet object
    std::vector<PlayerSetup> players;    // player id = index (player-list order)
    std::vector<StartingForce> forces;   // spawned in this order
    // Per row political leaning (GE 4.1 step 6). Empty = owner of the row's first starting force, else
    // the neutral player [L].
    std::vector<int32_t> leaning;
    // REMAINING_GAPS 1.4 campaign start (0x292590): Set_Tech_Level(start, sweep) per player. False for skirmish
    // (0x294fa0: tech 1, no sweep) and hand-built setups.
    bool tech_sweep_at_start = false;
    // #1022: Starting_Forces ships. A campaign (build_campaign_setup) sets false: each ship is a new fleet in slot 0, as
    // every created ship is (0x3fae10 -> 0x400b40 -> 0x401660 [H]). True [port] for the skirmish galaxy and hand-built
    // setups, which keep one starting fleet per owner and planet: a ship joins the owner's first idle orbit fleet there.
    bool starting_ships_join = true;
    // GALACTIC_REVEAL_CORRUPTION (GRC) 0: campaign Planet_Auto_Reveal (CampaignDataClass +0xCB, ctor true) -> galactic
    // mode +0x340.
    bool planet_auto_reveal = true;
    // the campaign's victory conditions (load_victory_rules); start() builds the per-player records from them.
    // Empty for skirmish and hand-built setups (no records: only story claims can end the game).
    VictoryRules victory;
    // mcx4 t01 (MCX4_RE_ANSWERS_GALACTIC Q1): the campaign's Special_Case_Production entries (Faction, Planet, Type) as
    // (planet type, object type), file order; the faction column is never read. Entries whose names do not resolve are
    // dropped here; start() keeps only types with Build_Requires_Initial_Placement (0x3fae10).
    std::vector<std::pair<uint32_t, uint32_t>> special_case_production;
    // mcx4 t07 (Q7.4): the campaign's Corruption_Level_Override pairs (planet type, int), file order; start() corrupts the
    // first planet of that type with Racketeering when the int is >= 1 (0x28dbe0 at L14).
    std::vector<std::pair<uint32_t, int32_t>> corruption_level_override;
    // mcx4 t07 (Q7.4 / Q7.6, copied at L14 by 0x28dbe0): Is_Autoresolve_Allowed (ctor true), Is_Story_Campaign and the
    // Autoresolve_Exclusion_Locations pairs (planet type, land) in file order.
    bool autoresolve_allowed = true;
    bool story_campaign = false;
    std::vector<std::pair<uint32_t, bool>> autoresolve_exclusions;
};

struct CampaignOptions {
    std::string human_faction;                  // empty = <Starting_Active_Player>
    std::string ai_difficulty = "Normal_Default";
};
// Builds a GalacticSetup from a campaign definition. Players: every faction the campaign names
// (Starting_Credits / Starting_Forces / Home_Location / AI_Player_Control / Starting_Active_Player)
// plus the first Is_Neutral faction, in FactionFiles order [L: the original's player-list order is not
// recovered]. AI = an AI_Player_Control entry other than "None".
// reads into `s` the campaign rule fields of MCX4_RE_ANSWERS_GALACTIC Q1 / Q7.4 / Q7.6 -
// Special_Case_Production, Corruption_Level_Override, Is_Autoresolve_Allowed, Is_Story_Campaign and
// Autoresolve_Exclusion_Locations (names resolved through `rules`; unresolved entries are dropped with a diagnostic).
// Called by build_campaign_setup.
void read_campaign_rule_fields(const data::CampaignDef& c, const GalacticRules& rules, GalacticSetup& s,
                               std::vector<std::string>* diagnostics = nullptr);
GalacticSetup build_campaign_setup(const data::GameDatabase& db, const GalacticRules& rules, std::string_view campaign,
                                   const CampaignOptions& options = {}, std::vector<std::string>* diagnostics = nullptr);

// ---- state ------------------------------------------------------------------------------------------------
struct IncomeEntry {
    uint8_t kind = kIncomeBase;
    float value = 0.0f;
    int32_t expiry = econ::kNoExpiry;  // removed when expiry < now
    // P4 sim: entries of Planet_Income_Bonus / _Gambling abilities (P4 4.1 / 4.2), keyed by (ability name CRC,
    // owner object). ability == 0: an S3 / story entry (none of these fields used or hashed).
    uint32_t ability = 0;        // special_name_crc(ability name)
    int32_t source = 0;          // ObjectId of the ability's owner (structure / unit)
    uint32_t tag = 0;            // source tag: CRC(Specific_Mod_Source_Text), else the owner's Text_ID CRC
    int32_t next_eval = 0;       // gambling: next evaluation frame
    uint32_t def = 0xFFFFFFFFu;  // SpecialRules::abilities index (derived from `ability`; not hashed)
};

// ObjectUnderConstructionClass (GE 2.1).
struct BuildEntry {
    uint32_t type = kNoIndex;
    float build_time = 0.0f;  // T seconds (+0x10)
    int32_t start = 0;        // timer start frame (+0x14)
    int32_t duration = 0;     // timer frames
    float remaining = 0.0f;   // remaining seconds when last advanced (+0x1c)
    int32_t player = kNoPlayer;
    float cost = 0.0f;        // C (+0x28)
    // [port] trace id: the sim's enqueue count when this entry was queued, so a queue trace tells two identical
    // entries apart (the tag field of the retail production.q2q, #1390). Not saved (0 after a load), not hashed,
    // read by nothing in the sim.
    uint32_t serial = 0;
};

struct PlayerState {
    uint32_t faction = kNoIndex;
    bool human = false;
    bool ai = false;
    uint32_t difficulty = kNoIndex;
    econ::CreditAccount account;  // credits +0x70, cap +0x74
    int32_t tech_level = 1;
    float tech_cost_mult = 1.0f;  // m_techupg (player +0x270 fold, min 0.0001) [M]
    bool cheat = false;           // player +0x3c0 [M]
    // P4 sim (special_systems.hpp)
    std::vector<uint32_t> bm_purchased;          // purchased black-market items (item indices, purchase order; P +0x430)
    bool bm_tutorial = false;                    // P +0x448 (Lua Set_Black_Market_Tutorial)
    bool sabotage_tutorial = false;              // P +0x449 (Lua Set_Sabotage_Tutorial)
    std::array<int32_t, 8> corruptions_completed{};  // P +0x458, per corruption type
    std::vector<uint32_t> locked_types;          // Lock_Tech list (P +0x1C0), lock order
    std::vector<uint32_t> unlocked_types;        // unlocked list (P +0x1B0, L1_S4_REMAINING 2.9), unlock order
    std::vector<uint32_t> production_disabled;   // production-disabled list (P +0x1E0; story ENABLE/DISABLE_BUILDABLE)
    // OI galactic (STRATEGIC_GAPS 1.3)
    int32_t max_tech_level = 5;                  // P +0x88 (step 7); default [L], story SET_MAX_TECH_LEVEL writes it
    std::vector<std::pair<uint32_t, int32_t>> built;  // lifetime build counts (P +0x198 map, 0x2821b0), first-build order
    // galab t06 (GALAB_ABILITIES_RE §8): the campaign Home_Location planet of the player's faction (player +0x188, set at
    // campaign setup for every player with a faction: 0x4af240, the first matching entry). Read by the AI token
    // Self.HomePlanet. Saved (v8); not hashed (fixed at setup, like the faction).
    PlanetIndex home = kInvalidPlanet;
    // #68 (player +0x338 / +0x340 planets, +0x350 types): the per-planet tactical upgrade list, {planet, upgrade type}
    // in append order, no repeated pair (0x27f9a0); a removal takes the pair out (0x2861f0). Written by the corruption
    // change effects (corruption_upgrades). Saved (v13); hashed in its own section once any player has an entry.
    std::vector<std::pair<PlanetIndex, uint32_t>> planet_upgrades;
    // #1239 (player +0x290 vector, +0x298 / +0x2a0; 0x27f900 appends without repeats [H]): the planet types whose
    // Planet_Capture_Bonus_Reward this player was paid, in capture order. The capture path (0x3fb5xx) pays a playable new
    // owner only when the type is not listed yet; SET_SANDBOX_OBJECTIVES (0x32bd10) reads it for the credit-bonus line.
    // Saved (v18). [port] Not hashed: it only gates the credit add, whose result is hashed.
    std::vector<uint32_t> capture_bonus_types;
};

// OI galactic: buildability 0x2804d0 (STRATEGIC_GAPS 1.3). `reason` = the out-argument code the GUI / Lua read (0 = the
// failing step writes none); `detail` = the step's detail value (required tech level, the missing type); `step` = the
// first failing step (1..24), 0 when buildable.
enum BuildReason : int32_t {
    kBuildOk = 0, kBuildTechLevel = 1, kBuildGroundBase = 2, kBuildStarBase = 3, kBuildRequiredStructure = 4,
    kBuildRequiredPlanet = 5, kBuildLimit = 6, kBuildInitiallyLocked = 7, kBuildPlanetRestricted = 8,
    kBuildHostileFleet = 10  // step 20: a visible fleet of another player in orbit, allies and neutrals included (#433)
};
struct BuildCheck {
    bool ok = false;
    int32_t step = 0;
    int32_t reason = kBuildOk;
    uint32_t detail = 0xFFFFFFFFu;
};

// VictoryClaim and StoryGates: galactic_parts.hpp.

// Player relation (player +0x370 table; L1_S4_REMAINING "Relations": 0 = allied incl. self, 1 = enemy). The values
// match lua::PlayerRelation so the Lua bridge can cast. Defaults [inferred, = the former stand-in]: Self on the
// diagonal, Neutral when either faction Is_Neutral, else Enemy.
enum class Relation : uint8_t { Self = 0, Ally = 1, Neutral = 2, Enemy = 3 };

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

struct PlanetState {
    bool is_planet = false;  // row has a planet object (scenery rows stay inert)
    uint32_t type = kNoIndex;
    ObjectHandle object;
    Vec3 position{};
    // ownership (data pack +0x68 control, +0x6c owner, +0x70 target control)
    bool initialised = false;  // D +0x1c9
    int32_t owner = kNoPlayer;
    float control = 0.0f;
    float target_control = 1.0f;
    int32_t leaning = kNoPlayer;
    // income
    int32_t base_value = 0;        // D +0x228 runtime base (from Planet_Credit_Value) [L init]
    float black_market = 1.0f;     // D +0x2a0
    bool black_market_influences = false;
    bool destroyed = false;        // D +0x2c8
    int8_t corruption = kCorruptionNone;  // D +0x2f4
    int32_t corrupting_player = kNoPlayer;
    // GRC 4.1 corruption transition. D +0x2e2 is the "gaining" flag (the field keeps its older name: engine/ai reads it).
    bool corruption_protected = false;    // D +0x2e2 gaining (transition to corrupted in progress)
    bool corruption_removing = false;     // D +0x2e3
    uint32_t corruption_start = 0;        // D +0x2e8 start frame
    uint32_t corruption_end = 0;          // D +0x2ec end frame
    uint32_t corruption_changed = 0;      // D +0x2f0 frame of the last completed change
    int8_t corruption_pending = kCorruptionNone;  // D +0x2f8 type being gained (-1 while removing / idle)
    int32_t corruption_pending_player = kNoPlayer;  // [port] corrupting_player once a gain completes
    // GRC 4.5 presentation: particle object D +0x300 present; pairs D +0x308..+0x31c (brightness, scale, energy as
    // start/end), rebuilt only where the original calls 0x3ff230. Not hashed (presentation).
    bool corruption_particles = false;
    std::array<float, 6> corruption_pairs{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    // GRC 1: revealed byte D +0x2c9 (the local player's, saved) and the orbit-presence delay counter D +0x2cc (not
    // saved, not hashed).
    bool revealed = false;
    int32_t reveal_delay = 0;
    // GRC 2.1: the stored visibility modifier lists D +0x1B8, one per player index (lazily sized; empty = no entries).
    // Only the explicit entries live here (Ground_Activated spies, story SET_PLANET_VISIBILITY_LEVEL, host adds); the
    // baseline, presence and always-on spy entries are derived at fold time (see GalacticSim::visibility_mask). Hashed in
    // the "VIS1" tail once any list holds an entry.
    std::vector<std::vector<VisibilityModifier>> visibility;
    float piracy_pool = 0.0f;             // D +0x2a4
    int32_t siphon_player = kNoPlayer;    // D +0x200
    float siphon_fraction = 0.0f;         // D +0x204
    int32_t siphon_until = 0;             // D +0x208
    float siphon_amount = 0.0f;           // D +0x20c
    // galab (GALAB_ABILITIES_RE §3): the siphoning hero's type D +0x218 and object D +0x220 (an ObjectId, 0 = none), set by
    // Siphon_Credits_Ability; read by Neutralize_Hero (§7). Saved (v8); hashed in the "GLB1" tail.
    uint32_t siphon_type = kNoIndex;
    int32_t siphon_source = 0;
    // The siphon record reset (0x3ff1f0; #134): player, amount, hero type and object. set_siphon starts from it too.
    // siphon_fraction and siphon_until keep their values (no reset site ever touched them; both are saved).
    void clear_siphon() {
        siphon_player = kNoPlayer;
        siphon_amount = 0.0f;
        siphon_type = kNoIndex;
        siphon_source = 0;
    }
    // galab (§4 / §5): the player holding this planet's Galaxy_Wide_Upgrade / Reduce_Technology_Price bonuses (kNoPlayer =
    // not applied yet). Saved (v8); hashed in the "GLB1" tail.
    int32_t bonus_holder = kNoPlayer;
    int32_t halt_until = INT32_MIN;       // credit halt list folded: halted while now <= halt_until [M]
    bool min_income_set = false, max_income_set = false;  // D +0x280 / +0x281
    float min_income = 0.0f, max_income = 0.0f;           // D +0x278 / +0x27c
    // (The per-planet build price / time modifiers m_planet_cost / m_planet are derived on demand from the holders present:
    // GalacticSim::production_bonus, A2K_T01_BUILD_COST_RE 1.2.)
    bool hidden = false;           // D +0x2e0 inaccessible
    bool in_battle = false;         // galactic conflict list (battles are tactical: never set by S3)
    std::vector<IncomeEntry> income;               // breakdown list D +0x268 (order matters)
    std::array<std::vector<BuildEntry>, 2> queue;  // ground, space
    // the initial last-run frames of the planet's two AIPlanetBuildQueues (ground, space), synced
    // Get_Int(1, 30) each, drawn in start() at the planet's PRODUCTION attach (GalacticSim::build_queue_phase). Fixed
    // after start(); 0 on a row without a planet. Saved (v3); not hashed (the AI's per-queue last-run frames that start
    // from them are hashed in its state, and the draws themselves move the hashed synced RNG).
    std::array<int32_t, 2> queue_phase{0, 0};
    // bases and forces
    int32_t starbase_level = 0;           // D +0x148
    int32_t starbase_owner = kNoPlayer;   // D +0x13c
    ObjectHandle starbase;
    std::vector<ObjectHandle> structures;  // ground structures (level = count) [M]
    std::vector<ObjectHandle> surface;     // ground units (D +0xe0)
    // REMAINING_GAPS 6.1: the influence set D +0xf0 (object ids, first-insertion order), written by the launch reveal.
    // No sim reader is known [M: feeds planet visibility]; not hashed.
    std::vector<int32_t> influence;
    std::vector<uint32_t> orbit;           // fleet indices in arrival order (D +0xc8)
    std::vector<uint32_t> links;           // route rows touching this planet, route order (D +0x58)
    // P4 sim
    int32_t sabotage_count = 0;            // D +0x350 [M]: sabotages done here (cost exponent)
    std::vector<RespawnEntry> respawns;    // hero spawn list D +0x240 (P4 6.2), scheduling order
    // AI_GALACTIC_TOKENS §9.4: the persisted tactical built objects D +0x10, list order (empty at the start; grows only in
    // fought, non-sandbox campaign land battles). Saved (galactic save v2); hashed by the battle host ("battle.state",
    // only planets with records) [port].
    std::vector<PersistedBuiltObject> built_objects;
    // #459: the persistent upgrade objects, add order (GalacticSim::add_upgrade_object). Saved (galactic save v14), hashed
    // only for planets with records.
    std::vector<PersistedUpgradeObject> upgrade_objects;
    // mcx4 t01 (MCX4_RE_ANSWERS_GALACTIC Q1): the initial-placement list PD +0x108 (data +0x110): the
    // Build_Requires_Initial_Placement types this planet may build (can-build step 24), filled once at start() from the
    // campaign's Special_Case_Production, file order, no duplicates. Saved (v10); not hashed (fixed after start()).
    std::vector<uint32_t> initial_placement;
};

struct FleetState {
    bool alive = false;
    ObjectHandle object;
    int32_t owner = kNoPlayer;
    std::vector<ObjectHandle> contents;
    std::vector<uint8_t> carried;          // per member, last departure's carrier simulation
    PlanetIndex planet = kInvalidPlanet;   // orbiting (kInvalidPlanet while in transit)
    PlanetIndex from = kInvalidPlanet, to = kInvalidPlanet;  // current / last hop
    std::vector<PlanetIndex> path;         // locomotor +0xb8, source first
    uint32_t path_index = 0;               // index of the hop target (+0x80)
    float base_speed = 0.0f;               // +0x64
    float hop_speed = 0.0f;                // +0x68
    Vec3 position{};
    Vec3 facing{};
    bool moving = false;
    // Orbit slot (legacy docs/re/GALAXY_MAP_PRESENTATION.md 1.3: fleet +0xc0 -> +0x48), the authoritative HUD slot state. Plain
    // data, serialisable as it is (N1: save `slot`, `want_planet`, `want_slot` per fleet and GalacticSim::slot_choices_).
    //   slot        0..kOrbitSlots-1 while orbiting a planet. Slots 1 and 2 are unique among the fleets of one owner at
    //               that planet; slot 0 may be shared (a created ship is a new fleet in slot 0, 0x401660 [H], #1022)
    //               (owners have separate slot spaces: the HUD resolves collisions between owners). -1 while in transit
    //               or when the owner already has kOrbitSlots fleets there (it takes the first slot that frees up).
    //   want_*      a requested slot at the next arrival at `want_planet` (FleetManagement op 8 with a destination
    //               planet); consumed (cleared) by that arrival or by a later request. -1 / kInvalidPlanet = none.
    int8_t slot = -1;
    PlanetIndex want_planet = kInvalidPlanet;
    int8_t want_slot = -1;
    // mcx4 t20 (MCX4_T09_RE_ANSWERS Q5): fleet data +0x95, set when a unit whose type has
    // Prevents_Story_Campaign_Autoresolve joins (GalacticSim::fleet_member_joined), never cleared. Saved (galactic v11).
    bool story_autoresolve_lock = false;
    // #456 (docs/re/STARBASE_ORBIT_FLEETS.md): fleet data +0x94, set by the FleetDataPackClass constructor (0x5528e0) [H]
    // and cleared only on the fleet of an AI magic spawn (HIJACK_UNIT 0x648370) [M, high]. Only a fleet with it set counts
    // in the starbase orbit test. A merge keeps the receiving fleet's value (0x433dd0) [H]. Saved (galactic v15).
    bool counts_for_starbase = true;
};

// ---- A2 galactic: AI-facing hooks (legacy docs/re/AI_GALACTIC_2.md §3.1, §5.4; legacy docs/re/COMMANDS.md id 8) -----------------------
// Income tick (AI_GALACTIC_2 §3.1, A2GAL_READINGS §1) [H]: inside the fiscal cycle's payment loop, right after a
// player's Add_Credits and before the next player is paid, one call for each non-human AI player whose cycle income
// I is not 0 (no call at all on a zero-income cycle). gain = the raw Player_Income I: before the AI
// Credit_Multiplier, the zero floor and the cap clamp; PAYG installments and refunds are not part of it.
// period_seconds = the income period T = Fiscal_Cycle_Time_In_Secs (0x4b2010, AI_GALACTIC_3 §8).
struct IncomeTick {
    int32_t player = kNoPlayer;
    float gain = 0.0f;
    float period_seconds = 0.0f;
    int32_t day = 0;    // galactic_day() once this cycle has finished (the counter increments after the loop)
    int32_t frame = 0;  // mode frame of the cycle
};
using IncomeHook = std::function<void(const IncomeTick&)>;
// AI credit notify (A2K_T10_CREDIT_NOTIFY_RE Q1) [H]: Add_Credits with its notify flag set, for a player with an AI
// system, tells the galactic AI budget the APPLIED amount (after the AI Credit_Multiplier, the zero floor and the cap
// clamp) through 0x4b0310 -> 0x615b40. No test of the amount's sign or of the current mode.
using CreditNotifyHook = std::function<void(int32_t player, float applied)>;

// FleetManagement (event id 8) ops. Op names are [M] (AI_GALACTIC §2.x, AI_GALACTIC_2 §5.4); payload use [port]:
//   kFleetForm   {target = planet, fleet = destination fleet (kNoObject = a new fleet), unit}: the unit leaves its
//                orbiting fleet at the planet and joins the destination (Launch_Units: launch, then form).
//   kFleetDetach {target = planet, fleet = source fleet or kNoObject, unit}: the unit becomes a fleet of its own.
//   kFleetMerge  {target = destination fleet, fleet = source fleet, unit = one unit or kNoObject = all of them}.
//   kFleetLaunch {target = destination fleet or kNoObject = the orbit fleet (found or made), unit = surface unit}. With
//                neither unit nor fleet: the issuer's whole garrison at that fleet's planet (#1822).
//   kFleetLand   {target = the planet below, fleet = orbiting fleet, unit = one ground unit or kNoObject = all}: they land
//                as far as the surface has room. On a defended foreign surface they invade it instead, and a whole fleet
//                brings the troops of every idle fleet the issuer has in that orbit (#1821).
// Only the issuer's idle fleets in orbit of one planet take part; nothing moves between planets. Ignored (NotAllowed)
// while the galactic pause counter is raised (legacy docs/re/COMMANDS.md §6.2 "battle pending": counter 0x140b1540c = the galactic
// pause, legacy docs/re/STORY.md §4.1) or the story block holds (GalacticSim::paused()); MoveThroughObjects likewise.
// enqueue() refusal for the galactic population cap (AI_GALACTIC_3 §3.5; RejectReason::FirstCustom).
inline constexpr RejectReason kRejectPopulationCap = RejectReason::FirstCustom;

// OI galactic (STRATEGIC_GAPS 1.7, executor 0x5af260): the remaining ops.
//   kFleetJoin     {fleet = a fleet, a fleet member or a planet object, unit}: the unit (in an idle orbit fleet of the
//                  issuer, or on the issuer's surface: launched first) joins that fleet; a planet = land there (op 5).
//   kFleetMoveNew / kFleetMoveNewFlag {target = planet, unit, a = destination planet}: the unit becomes a new fleet that
//                  moves toward `a` (op 7's fleet flag 0x435680 is not modelled: same as op 6). With neither unit nor
//                  fleet: the issuer's whole garrison at `target` (#1822).
//   kFleetSlot     {fleet, slot, a}: orbit slot (FleetState::slot). a = kNoObject (or the fleet's own planet): the
//                  orbiting fleet moves to `slot`, or merges into the issuer's fleet already in it (the HUD's drop on an
//                  occupied slot). a = another planet: the slot the fleet takes on arrival there (FleetState::want_*),
//                  issued just before the move order; an occupied slot at arrival means merge into that fleet.
//   Ops 0 / 2 / 4 / 6 / 7 (a new fleet) take the slot to give it in `b` (0..kOrbitSlots-1; kNoObject = the first free
//   one; a taken slot is ignored). For ops 6 / 7 it is the slot at the destination `a`.
// limit: retail GALAXY_MAP_PRESENTATION §1.2 (3 g_planet_fleet, 0x3d3790)
inline constexpr int32_t kOrbitSlots = 3;  // fleet slots per owner above a planet (g_planet_fleet slot 0..2)
// The op codes and the event builder live in engine/commands (event_types.hpp FleetOp, command.hpp
// fleet_management_event), shared with the galactic HUD; re-exported here.
using commands::FleetOp;
using enum commands::FleetOp;
using commands::fleet_management_event;

// ---- S10 battle transitions hook (legacy docs/re/BATTLE_TRANSITIONS.md; implemented by conflicts.hpp) ----------------
// Installed with GalacticSim::set_conflict_hooks (null = the S3 behaviour: no conflicts queued, Invade refused
// against hostile ground forces). Called from serial code only.
class ConflictHooks {
public:
    virtual ~ConflictHooks() = default;
    // A fleet of `attacker` stopped in orbit of `planet` and the orbit-entry test found a conflict (§1.2).
    virtual void on_space_conflict(PlanetIndex planet, int32_t attacker) = 0;
    // Invade against hostile ground forces (§1.3): `units` = the invading ground units in orbit. True =
    // queued (the command succeeds), false = refused.
    virtual bool on_invade(int32_t attacker, PlanetIndex planet, std::span<const ObjectHandle> units) = 0;
    // End of the galactic GOM service (§1.4), every galactic tick, also while the galactic pause is raised.
    virtual void on_service_tail() = 0;
    // 0x2b0350 (REMAINING_GAPS 6.4, BT §1.4 step 2): `player` is attacker or defender of a conflict in either queue.
    virtual bool in_queued_conflict(int32_t /*player*/) const { return false; }
    // #189 (docs/re/CHANGE_OWNER_EVACUATION.md): Change_Owner 0x3f7280 of a planet whose old owner is the local player,
    // before the owner change: `player`'s orbit objects get the battle retreat's move (0x2ba6c0) and its surface units
    // retreat into a fleet (0x2ba850, flag clear). Without hooks nothing leaves.
    virtual void evacuate_owner_change(PlanetIndex /*planet*/, int32_t /*player*/) {}
    // #1841: `a`'s relation entry for `b` was written (GalacticSim::set_relation). Retail has one table for the galaxy and
    // the battle, so the running battle's table follows.
    virtual void on_relation(int32_t /*a*/, int32_t /*b*/, Relation /*r*/) {}
};

}  // namespace alamo::galactic
