// Galactic AI perception tokens on the S3 GalacticSim (see galactic_ai_tokens.hpp). The rule of every leaf is
// legacy docs/re/AI_GALACTIC_TOKENS.md; [port] marks a stand-in for data the port does not have.
#include "alamo/ai/galactic_ai_tokens.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include "alamo/ai/ai_budget.hpp"
#include "alamo/ai/ai_free_store_path.hpp"
#include "alamo/ai/ai_types.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/economy.hpp"  // build_time_t0 (0x371230)
#include "alamo/galactic/fleet_path.hpp"
#include "alamo/objects/enums.hpp"
#include "galactic_slots.hpp"

namespace alamo::ai {

namespace gal = alamo::galactic;
using objects::ObjectHandle;

uint64_t galactic_ai_structure_mask(std::span<const GalacticAiTypeInfo> types, uint32_t type,
                                   const objects::EnumConverter* categories) {
    const uint64_t m = type < types.size() ? types[type].garrison_mask : 0u;
    return m != 0 ? m : ai_category_bit("Capital", categories);
}

bool GalacticAiTypeInfo::has_category(std::string_view c) const {
    for (const std::string& s : categories)
        if (ai_iequal(s, c)) return true;
    return false;
}

uint64_t ai_category_bit(std::string_view name, const objects::EnumConverter* categories) {
    static const objects::EnumRegistry reg;
    // A2k t06 (OBJECT_TYPES §9.1): a discarded converter fails every conversion (0), it does not fall back.
    const objects::EnumConverter& c = categories ? *categories : reg.get(objects::EnumId::GameObjectCategory);
    const auto v = c.lookup(name);
    return v ? static_cast<uint64_t>(*v) : 0u;
}

void fill_category_masks(std::vector<GalacticAiTypeInfo>& types, const objects::EnumConverter* categories) {
    for (GalacticAiTypeInfo& t : types) {
        uint64_t m = 0;
        for (const std::string& c : t.categories) m |= ai_category_bit(c, categories);
        t.category_mask = m;
    }
}

double galactic_ai_member_force(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types, uint32_t type,
                                int32_t owner, uint64_t mask, bool exact) {
    const auto& gt = sim.rules().types;
    double sum = 0.0;
    if (type >= types.size()) return sum;
    // Per-tech members (0x373f40 count / 0x373e30 type / 0x373d30 count, tech = the owner's tech level +0x84).
    // A level without entries falls back to the highest lower level with entries for the planet-level leaves (0x373f40 /
    // 0x373e30 / 0x373d30 [H]); the player-level tokens use the exact list (0x373fd0 / 0x373ee0, `exact`, no fall back)
    // (A2F_RE_READS §2). The original returns nothing for tech >= 6; the port clamps to slot 5 (unreachable in vanilla).
    const auto players = sim.players();
    const int32_t tech = owner >= 0 && static_cast<size_t>(owner) < players.size() ? players[static_cast<size_t>(owner)].tech_level : 0;
    for (int32_t n = std::min(tech, static_cast<int32_t>(kSpawnTechSlots) - 1); n >= 0; --n) {
        const std::vector<SpawnMember>& list = types[type].spawn_tech[static_cast<size_t>(n)];
        if (list.empty()) {
            if (exact) break;
            continue;
        }
        for (const SpawnMember& m : list)
            if (m.type < types.size() && m.type < gt.size() && m.count > 0 && (types[m.type].category_mask & mask) != 0)
                sum += static_cast<double>(gt[m.type].ai_combat_power) * static_cast<double>(m.count);
        break;
    }
    return sum;
}

double galactic_ai_planet_force(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types, PlanetIndex planet,
                                int32_t self, bool enemy, bool space, uint64_t mask, const objects::EnumConverter* categories) {
    const auto planets = sim.planets();
    const auto players = sim.players();
    const gal::GalacticRules& rules = sim.rules();
    const objects::ObjectStore& st = sim.store();
    if (static_cast<size_t>(planet) >= planets.size()) return 0.0;
    auto valid = [&](int32_t p) { return p >= 0 && static_cast<size_t>(p) < players.size(); };
    auto neutral = [&](int32_t p) {
        const uint32_t f = valid(p) ? players[static_cast<size_t>(p)].faction : gal::kNoIndex;
        return f < rules.factions.size() && rules.factions[f].is_neutral;
    };
    // Side filter [H]: Enemy 0x39a4e0 (hostile to Self), Friendly 0x39a2c0 (Self or an ally); unowned matches neither.
    auto side = [&](int32_t owner) {
        if (!valid(owner) || !valid(self)) return false;
        if (enemy) return sim.is_hostile(self, owner);
        return owner == self || (!sim.is_hostile(self, owner) && !neutral(owner) && !neutral(self));
    };
    auto power = [&](uint32_t t) { return t < rules.types.size() ? static_cast<double>(rules.types[t].ai_combat_power) : 0.0; };
    auto type_mask = [&](uint32_t t) { return t < types.size() ? types[t].category_mask : uint64_t{0}; };
    const gal::PlanetState& ps = planets[static_cast<size_t>(planet)];
    double sum = 0.0;
    if (space) {  // 0x6dbd50
        for (const uint32_t f : ps.orbit) {
            if (f >= sim.fleets().size()) continue;
            const gal::FleetState& fl = sim.fleets()[f];
            if (!fl.alive || fl.moving || !side(fl.owner)) continue;
            for (const ObjectHandle u : fl.contents) {
                if (!st.alive(u)) continue;
                const uint32_t t = static_cast<uint32_t>(st.type(u));
                if ((type_mask(t) & mask) != 0) sum += power(t);
                sum += galactic_ai_member_force(sim, types, t, fl.owner, mask);  // "+ its per-tech members" [H; port list]
            }
        }
        if (side(ps.owner)) {
            // A2I_TOKENS_RE §2.1 [H]. The starbase type's per-tech members with the tech of its owner (D +0x74; the port
            // reads the starbase object's owner: PlanetState::starbase_owner can be -1 while the object lives, seen in the
            // HotM human run), none when that owner is no player; not the starbase's own power.
            if (ps.starbase && st.alive(ps.starbase) && valid(st.owner(ps.starbase)))
                sum += galactic_ai_member_force(sim, types, static_cast<uint32_t>(st.type(ps.starbase)), st.owner(ps.starbase), mask);
            // Then the own power of the ground structures D +0x158 whose type byte +0x1E (Is_Special_Weapon_In_Space) is
            // set, then of every orbital structure D +0x170 (no +0x1E test), each when `mask` meets the type's structure
            // mask +0x1658 (Capital when 0, Capital from `categories`). The port keeps both families in `structures`:
            // DUMMY_ORBITAL_STRUCTURE (0x60) types are the orbital ones. Vanilla: none of these types has AI_Combat_Power,
            // so this adds 0.
            for (const bool orbital : {false, true})
                for (const ObjectHandle s : ps.structures) {
                    if (!st.alive(s)) continue;
                    const uint32_t t = static_cast<uint32_t>(st.type(s));
                    if (t >= rules.types.size() || gal::is_orbital_structure_type(rules.types[t]) != orbital) continue;
                    if (!orbital && !(t < types.size() && types[t].special_weapon_space)) continue;
                    if ((mask & galactic_ai_structure_mask(types, t, categories)) != 0) sum += power(t);
                }
        }
    } else {  // 0x6d95d0
        for (const ObjectHandle u : ps.surface)
            if (st.alive(u) && side(st.owner(u)) && (type_mask(static_cast<uint32_t>(st.type(u))) & mask) != 0)
                sum += power(static_cast<uint32_t>(st.type(u)));
        // The per-tech members of every ground structure (D +0x158 only: orbital structures are skipped) with the tech of
        // the structure's own owner (S +0x58), not their own power and no structure mask (A2I_TOKENS_RE §2.2) [H].
        if (side(ps.owner))
            for (const ObjectHandle s : ps.structures) {
                if (!st.alive(s)) continue;
                const uint32_t t = static_cast<uint32_t>(st.type(s));
                if (t < rules.types.size() && gal::is_orbital_structure_type(rules.types[t])) continue;
                sum += galactic_ai_member_force(sim, types, t, st.owner(s), mask);
            }
        // mcx8 t08 (AI_GALACTIC_TOKENS §2 row GroundTotalUnnormalized, §7 item 4) [H]: with side Enemy and a total > 0,
        // + the power (int) of every Potential_Indigenous_Power entry of the planet's type (type +0x20C8, list order) whose
        // unit type is affiliated (0x3751a0) with some player hostile to Self. No category mask or fog test.
        if (enemy && sum > 0.0 && ps.type < types.size() && valid(self))
            for (const SpawnMember& e : types[ps.type].indigenous_power) {
                bool hostile = false;
                for (int32_t q = 0; q < static_cast<int32_t>(players.size()) && !hostile; ++q)
                    hostile = sim.is_hostile(self, q) && sim.type_affiliated(e.type, q);
                if (hostile) sum += static_cast<double>(e.count);
            }
    }
    return sum;
}

double galactic_ai_game_age(int32_t frame) {
    return static_cast<double>(frame) * static_cast<double>(kAiSecondsPerFrame);
}

double galactic_ai_time_since_corruption_change(int32_t frame, int32_t stamp) {
    const auto d = static_cast<uint32_t>(frame) - static_cast<uint32_t>(stamp);  // 32-bit subtraction, read unsigned
    const float t = static_cast<float>(d) * kAiSecondsPerFrame;                    // cvtsi2ss (64-bit source), mulss
    return static_cast<double>(t);
}

double galactic_ai_time_since_stamp(int32_t frame, int32_t stamp) {
    if (stamp < 0) return static_cast<double>(1.0e18f);  // f64 constant 0x85b8c0 = 999999984306749440.0
    const auto d = static_cast<int32_t>(static_cast<uint32_t>(frame) - static_cast<uint32_t>(stamp));
    return static_cast<double>(d) * static_cast<double>(kAiSecondsPerFrame);
}

double galactic_ai_hull_fraction(float health, float max_health) {
    if (!(max_health > 0.0f) || !(health > 0.0f)) return 1.0;
    return static_cast<double>(health) / static_cast<double>(max_health);
}

double galactic_ai_enemy_strength(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types, PlanetIndex planet,
                                  int32_t self, bool space, uint64_t mask, const objects::EnumConverter* categories,
                                  const GalacticSimTokenResolver* leaves) {
    // AI_GALACTIC_TOKENS §9.2 [H]. Effective mask = the given mask, or all bits for 0 (the leaf binds no Parameter_Category).
    const uint64_t m = mask != 0 ? mask : kAllCategories;
    // 2. The perception leaf Target.EnemyForce.<layer>TotalUnnormalized (members only; a failing leaf counts 0.0). Through
    // the AI's leaf cache when given (§9.6 / §9.9: the entry an equation or an earlier contrast stored, up to 15 s old).
    double s = 0.0;
    if (leaves) {
        if (!leaves->enemy_force(self, planet, space, mask, s)) s = 0.0;
    } else {
        s = galactic_ai_planet_force(sim, types, planet, self, true, space, m, categories);
    }
    if (static_cast<size_t>(planet) >= sim.planets().size()) return s;
    const gal::PlanetState& ps = sim.planets()[static_cast<size_t>(planet)];
    // 3. Ownership gate 0x4ad9f0 (PHASE2_ANSWERS §7): held by the AI or an ally (owner set, relation Self / Ally, control
    // > 0) -> nothing more. Every other owner passes, pirates, the neutral player and an unowned planet included.
    if (ps.owner >= 0 && sim.allied(self, ps.owner) && ps.control > 0.0f) return s;
    const objects::ObjectStore& st = sim.store();
    const auto& gt = sim.rules().types;
    auto power = [&](uint32_t t) { return t < gt.size() ? static_cast<double>(gt[t].ai_combat_power) : 0.0; };
    auto matches = [&](uint32_t t) { return t < types.size() && (types[t].category_mask & m) != 0; };
    if (space) {
        // 5. The starbase TYPE (D+0xB8 -> +0x140, 0x3f8b40) when its category mask +0x1648 meets the mask: + its own power.
        const uint32_t t = sim.starbase_type(planet);
        if (t != gal::kNoIndex && matches(t)) s += power(t);
    } else {
        // 6. Every ground structure (D+0x158, list order; the port's orbital structures are not in that list) whose type
        // meets the mask: + its own power. Then 0x4b8000(D, mask): the persisted tactical built objects (planet data +0x10,
        // §9.4) in list order, the float AI_Combat_Power of each record whose type's category mask +0x1648 meets the mask
        // (no owner or alive test: the records are types), summed in float and added widened.
        for (const ObjectHandle u : ps.structures) {
            if (!st.alive(u)) continue;
            const auto t = static_cast<uint32_t>(st.type(u));
            if (t < gt.size() && gal::is_orbital_structure_type(gt[t])) continue;
            if (matches(t)) s += power(t);
        }
        float persisted = 0.0f;
        for (const gal::PersistedBuiltObject& r : ps.built_objects)
            if (r.type < gt.size() && matches(r.type)) persisted += gt[r.type].ai_combat_power;
        s += static_cast<double>(persisted);
    }
    return s;
}

std::vector<GalacticContrastEntry> galactic_ai_contrast_list(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                                             PlanetIndex planet, int32_t self, std::span<const uint64_t> row_masks,
                                                             double scale, const objects::EnumConverter* categories,
                                                             const GalacticSimTokenResolver* leaves) {
    // 0x5f1990 (AI_GALACTIC_TOKENS §9.2 layer order) [H]: ground total (flag 1), space total (flag 0), the typed ground rows,
    // the typed space rows; a layer's typed rows are 0 when its total is <= 0; the totals are not scaled.
    std::vector<GalacticContrastEntry> out;
    out.reserve(2 + 2 * row_masks.size());
    const double ground = galactic_ai_enemy_strength(sim, types, planet, self, false, 0, categories, leaves);
    const double space = galactic_ai_enemy_strength(sim, types, planet, self, true, 0, categories, leaves);
    out.push_back({-1, false, ground});
    out.push_back({-1, true, space});
    for (const bool sp : {false, true}) {
        const double total = sp ? space : ground;
        for (size_t j = 0; j < row_masks.size(); ++j) {
            const double v =
                total > 0.0 ? galactic_ai_enemy_strength(sim, types, planet, self, sp, row_masks[j], categories, leaves) * scale : 0.0;
            out.push_back({static_cast<int32_t>(j), sp, v});
        }
    }
    return out;
}

namespace {

constexpr double kNever = 1.0e18;              // TimeSince* of an event that never happened [H]
// the GameConstants the tokens normalise by are read from the data (AI_GALACTIC_TOKENS §2 neighbour lists and
// the §4 / §5 tables [H]): MaximumFleetMovementDistance GC+0x108 (the galaxy map's copy), MaximumPoliticalControl +0xF0,
// MaximumStarbaseLevel +0xF4, MaximumGroundbaseLevel +0xF8, MaximumSpecialStructures +0xFC (EconomyConstants). A
// divisor of 0 divides as retail does (double; only MaxStructureSlots fails, its §4 row), except the fleet distance:
// [port] a radius of 0 divides by 1e-30, so the planet's own d = 0 term is 0 instead of retail's 0/0 NaN (a NaN score
// would reach the AI's sorts, where it is undefined behaviour).
double fleet_distance(const gal::GalacticSim& s) { return std::max(static_cast<double>(s.map().max_fleet_move_distance), 1e-30); }
double gc_int(int32_t v) { return static_cast<double>(v); }
constexpr int32_t kLifeForever = -1;

// Galactic_Hints hint-set defaults [H].
constexpr std::string_view kGalacticHints[] = {"CHOKEPOINT", "OFFENSEDELAYGROUND", "OFFENSEDELAYSPACE", "PRIORITYTARGET"};

// the token spec table - one row per root-relative, upper-case path a resolve_* handler below evaluates (mcx0
// t05's path registry), with what its leaf cache and the fog recompute need. Read by the registry (path_registered,
// registered_paths, implements() and the load report's ai.token_coverage), by the handlers (every cached leaf takes its
// key and lifetime from its row: cached() with token_spec() for a literal path, a compile error when the path has no
// row, or spec_of() for a matched runtime path) and by the signal 0xE recompute (the rows with a fog mask), so a cache
// key or a fog mask is written once. GalacticSimTokenResolver::dispatches() runs the handlers themselves, and the registry
// test (tests/test_ai_galactic_part1.cpp test_token_registry) checks the two agree path by path in both directions; the
// fogged-leaf test checks that evaluating each fogged path fills the cache entry its row names.
//   key       the leaf cache key (AI_GALACTIC_TOKENS §9.9; Force: the EnemyForce side's, key_f the FriendlyForce side's);
//             empty = not cached by this resolver (lifetime 0, or a delegating path)
//   life      the cache lifetime in seconds (kLifeForever = kept for the game)
//   fog       q6 t18 (§9.9): the leaf mask M of a fogged leaf the port caches; fog_order its place in the 0xE recompute
//             of its evaluator (planet evaluator first, then FriendlyForce, then EnemyForce [M: the signal's listener
//             order])
enum class TokenScope : uint8_t { Player, Target, Force, Game };
struct TokenSpec {
    TokenScope scope;
    std::string_view path, key, key_f;
    int32_t life;
    uint32_t fog;
    uint8_t fog_order;
    std::string_view key_for(bool enemy) const { return scope == TokenScope::Force && !enemy ? key_f : key; }
};
constexpr TokenSpec kTokenSpecs[] = {
    // Self / Human / Enemy (resolve_player); "HOMEPLANET." + a target path delegates to resolve_target.
    {TokenScope::Player, "ACTIVEGOALS", "", "", 0, 0x0, 0},
    {TokenScope::Player, "ANYCURRENTTHREATS", "P:ANYCURRENTTHREATS", "", 15, 0x0, 0},
    {TokenScope::Player, "AVERAGEAGEOFGROUNDINTELLIGENCE", "", "", 0, 0x0, 0},
    {TokenScope::Player, "AVERAGEAGEOFSPACEINTELLIGENCE", "", "", 0, 0x0, 0},
    {TokenScope::Player, "AVERAGEGROUNDBASE", "P:AVERAGEGROUNDBASE", "", 5, 0x0, 0},  // #692
    {TokenScope::Player, "AVERAGESTARBASE", "P:AVERAGESTARBASE", "", 9, 0x0, 0},      // #692
    {TokenScope::Player, "BUDGETALLOCATION", "P:BUDGETALLOCATION", "", 2, 0x0, 0},
    {TokenScope::Player, "BUDGETFRACTIONTOBUILD", "P:BUDGETFRACTIONTOBUILD", "", 5, 0x0, 0},
    {TokenScope::Player, "CANADVANCETECH", "P:CANADVANCETECH", "", 6, 0x0, 0},
    {TokenScope::Player, "CREDITSUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Player, "GROSSINCOMENBPTM", "P:GROSSINCOMENBPTM", "", 7, 0x0, 0},
    {TokenScope::Player, "GROSSINCOMENBTF", "P:GROSSINCOMENBTF", "", 7, 0x0, 0},
    {TokenScope::Player, "GROSSINCOMEUNNORMALIZED", "P:GROSSINCOMEUNNORMALIZED", "", 7, 0x0, 0},
    {TokenScope::Player, "GROUNDDEFENDEDPLANETS", "P:GROUNDDEFENDEDPLANETS", "", 5, 0x0, 0},
    {TokenScope::Player, "GROUNDTOTALUNNORMALIZED", "P:GROUNDTOTALUNNORMALIZED", "", 10, 0x0, 0},
    {TokenScope::Player, "HASGROUNDBASEOFLEVEL", "P:HASGROUNDBASEOFLEVEL", "", 3, 0x0, 0},
    {TokenScope::Player, "HASSTARBASEOFLEVEL", "P:HASSTARBASEOFLEVEL", "", 3, 0x0, 0},
    {TokenScope::Player, "HASSTRUCTURE", "P:HASSTRUCTURE", "", 3, 0x0, 0},
    {TokenScope::Player, "HASTECHTOPRODUCE", "P:HASTECHTOPRODUCE", "", 8, 0x0, 0},
    {TokenScope::Player, "HASUNIT", "P:HASUNIT", "", 8, 0x0, 0},
    {TokenScope::Player, "ISDIFFICULTY", "", "", 0, 0x0, 0},
    {TokenScope::Player, "ISFACTION", "", "", 0, 0x0, 0},
    {TokenScope::Player, "MAINTENANCE", "P:MAINTENANCE", "", 7, 0x0, 0},
    {TokenScope::Player, "MAINTENANCEUNNORMALIZED", "P:MAINTENANCEUNNORMALIZED", "", 7, 0x0, 0},
    {TokenScope::Player, "MAXALLPLANETSINCOMEUNNORMALIZED", "P:MAXALLPLANETSINCOMEUNNORMALIZED", "", kLifeForever, 0x0, 0},
    {TokenScope::Player, "MAXEDGROUNDBASES", "P:MAXEDGROUNDBASES", "", 5, 0x0, 0},
    {TokenScope::Player, "MAXEDSTARBASES", "P:MAXEDSTARBASES", "", 5, 0x0, 0},
    {TokenScope::Player, "MAXGROUNDBASELEVEL", "P:MAXGROUNDBASELEVEL", "", 4, 0x0, 0},
    {TokenScope::Player, "MAXGROUNDBASELEVELUNNORMALIZED", "P:MAXGROUNDBASELEVELUNNORMALIZED", "", 4, 0x0, 0},
    {TokenScope::Player, "MAXOWNEDPLANETSINCOMEUNNORMALIZED", "P:MAXOWNEDPLANETSINCOMEUNNORMALIZED", "", 7, 0x0, 0},
    {TokenScope::Player, "MAXSTARBASELEVEL", "P:MAXSTARBASELEVEL", "", 4, 0x0, 0},
    {TokenScope::Player, "MAXSTARBASELEVELUNNORMALIZED", "P:MAXSTARBASELEVELUNNORMALIZED", "", 4, 0x0, 0},
    {TokenScope::Player, "NETINCOMENBPTM", "P:NETINCOMENBPTM", "", 7, 0x0, 0},
    {TokenScope::Player, "NETINCOMENBTF", "P:NETINCOMENBTF", "", 7, 0x0, 0},
    {TokenScope::Player, "NETINCOMEUNNORMALIZED", "P:NETINCOMEUNNORMALIZED", "", 7, 0x0, 0},
    {TokenScope::Player, "NUMGROUNDBASEOFLEVEL", "P:NUMGROUNDBASEOFLEVEL", "", 3, 0x0, 0},
    {TokenScope::Player, "NUMSTARBASEOFLEVEL", "P:NUMSTARBASEOFLEVEL", "", 3, 0x0, 0},
    {TokenScope::Player, "NUMSTRUCTURE", "P:NUMSTRUCTURE", "", 3, 0x0, 0},
    {TokenScope::Player, "PLANETSCONTROLLED", "P:PLANETSCONTROLLED", "", 3, 0x0, 0},
    {TokenScope::Player, "PLANETSCONTROLLEDUNNORMALIZED", "P:PLANETSCONTROLLEDUNNORMALIZED", "", 3, 0x0, 0},
    {TokenScope::Player, "SPACEDEFENDEDPLANETS", "P:SPACEDEFENDEDPLANETS", "", 5, 0x0, 0},
    {TokenScope::Player, "SPACETOTALUNNORMALIZED", "P:SPACETOTALUNNORMALIZED", "", 10, 0x0, 0},
    {TokenScope::Player, "STORYTRIGGER", "", "", 0, 0x0, 0},
    {TokenScope::Player, "STRUCTURECOUNT", "P:STRUCTURECOUNT", "", 4, 0x0, 0},
    {TokenScope::Player, "TECHLEVEL", "", "", 0, 0x0, 0},
    {TokenScope::Player, "TIMESINCEGROUNDATTACKER", "", "", 0, 0x0, 0},
    {TokenScope::Player, "TIMESINCEGROUNDDEFENDER", "", "", 0, 0x0, 0},
    {TokenScope::Player, "TIMESINCESPACEATTACKER", "", "", 0, 0x0, 0},
    {TokenScope::Player, "TIMESINCESPACEDEFENDER", "", "", 0, 0x0, 0},
    {TokenScope::Player, "WORSTISLANDFRACTIONOFLARGEST", "", "", 0, 0x0, 0},
    // Target / Location (resolve_target); "ENEMYFORCE." / "FRIENDLYFORCE." + a force path delegates to resolve_force.
    {TokenScope::Target, "ACTIVETRADEROUTES", "T:ACTIVETRADEROUTES", "", 15, 0x8, 4},
    {TokenScope::Target, "BASEINCOME", "T:BASEINCOME", "", 15, 0x0, 0},
    {TokenScope::Target, "BASEINCOMENBTP", "T:BASEINCOMENBTP", "", 15, 0x0, 0},
    {TokenScope::Target, "BLACKMARKETABILITIESAVAILABLE", "T:BLACKMARKETABILITIESAVAILABLE", "", 5, 0x0, 0},
    {TokenScope::Target, "BLACKMARKETMINIMUMABILITYPRICE", "T:BLACKMARKETMINIMUMABILITYPRICE", "", 6, 0x0, 0},
    {TokenScope::Target, "BLACKMARKETPRICEMODIFIER", "T:BLACKMARKETPRICEMODIFIER", "", kLifeForever, 0x0, 0},
    {TokenScope::Target, "CONNECTSISOLATEDPLANETSBYFORCE", "", "", 0, 0x0, 0},
    {TokenScope::Target, "CONNECTSISOLATEDPLANETSBYLENGTH", "", "", 0, 0x0, 0},
    {TokenScope::Target, "CONNECTSLARGESTISLANDS", "", "", 0, 0x0, 0},
    {TokenScope::Target, "ENEMYEXTERNALCONNECTIVITY", "T:ENEMYEXTERNALCONNECTIVITY", "", 15, 0x0, 0},
    {TokenScope::Target, "ENEMYINTERNALCONNECTIVITY", "T:ENEMYINTERNALCONNECTIVITY", "", 15, 0x0, 0},
    {TokenScope::Target, "FRIENDLYEXTERNALCONNECTIVITY", "T:FRIENDLYEXTERNALCONNECTIVITY", "", 15, 0x0, 0},
    {TokenScope::Target, "FRIENDLYINTERNALCONNECTIVITY", "T:FRIENDLYINTERNALCONNECTIVITY", "", 15, 0x0, 0},
    {TokenScope::Target, "GROUNDBASELEVEL", "", "", 0, 0x0, 0},
    {TokenScope::Target, "GROUNDBASELEVELUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Target, "HASCREDITSIPHON", "", "", 0, 0x0, 0},
    {TokenScope::Target, "HASGROUNDBASEOFLEVEL", "", "", 0, 0x0, 0},
    {TokenScope::Target, "HASINDIGENOUSUNITS", "", "", 0, 0x0, 0},
    {TokenScope::Target, "HASSTARBASEOFLEVEL", "", "", 0, 0x0, 0},
    {TokenScope::Target, "HASSTRUCTURE", "T:HASSTRUCTURE", "", 13, 0x200, 5},
    {TokenScope::Target, "HINTS.CHOKEPOINT", "", "", 0, 0x0, 0},
    {TokenScope::Target, "HINTS.OFFENSEDELAYGROUND", "", "", 0, 0x0, 0},
    {TokenScope::Target, "HINTS.OFFENSEDELAYSPACE", "", "", 0, 0x0, 0},
    {TokenScope::Target, "HINTS.PRIORITYTARGET", "", "", 0, 0x0, 0},
    {TokenScope::Target, "INCOMEUNNORMALIZED", "T:INCOMEUNNORMALIZED", "", 15, 0x8, 3},
    {TokenScope::Target, "ISBUILDING", "", "", 0, 0x0, 0},  // #692
    {TokenScope::Target, "ISCONNECTEDTO", "T:ISCONNECTEDTO", "", 5, 0x0, 0},
    {TokenScope::Target, "ISCONNECTEDTOCORRUPTION", "T:ISCONNECTEDTOCORRUPTION", "", 4, 0x0, 0},
    {TokenScope::Target, "ISCORRUPTED", "T:ISCORRUPTED", "", 3, 0x0, 0},
    {TokenScope::Target, "ISCORRUPTIONTRANSITIONACTIVE", "T:ISCORRUPTIONTRANSITIONACTIVE", "", 2, 0x0, 0},
    {TokenScope::Target, "ISFACTION", "", "", 0, 0x0, 0},
    {TokenScope::Target, "ISHUMANCONTROLLED", "", "", 0, 0x0, 0},
    {TokenScope::Target, "ISSURFACEACCESSIBLE", "", "", 0, 0x0, 0},
    {TokenScope::Target, "MARKUP", "", "", 0, 0x0, 0},
    {TokenScope::Target, "MAXGROUNDBASELEVEL", "", "", 0, 0x0, 0},
    {TokenScope::Target, "MAXGROUNDBASELEVELUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Target, "MAXSTARBASELEVEL", "", "", 0, 0x0, 0},
    {TokenScope::Target, "MAXSTARBASELEVELUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Target, "MAXSTRUCTURESLOTS", "", "", 0, 0x0, 0},
    {TokenScope::Target, "MAXSTRUCTURESLOTSUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Target, "OPENGROUNDCOMPANYSLOTS", "T:OPENGROUNDCOMPANYSLOTS", "", 13, 0x80, 2},
    {TokenScope::Target, "OPENSTRUCTURESLOTS", "T:OPENSTRUCTURESLOTS", "", 15, 0x200, 1},
    {TokenScope::Target, "OPENSTRUCTURESLOTSUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Target, "OWNER.BUDGETALLOCATION", "", "", 0, 0x0, 0},
    {TokenScope::Target, "OWNER.ISFACTION", "", "", 0, 0x0, 0},
    {TokenScope::Target, "OWNER.TIMESINCEGROUNDATTACKER", "", "", 0, 0x0, 0},
    {TokenScope::Target, "OWNER.TIMESINCEGROUNDDEFENDER", "", "", 0, 0x0, 0},
    {TokenScope::Target, "OWNER.TIMESINCESPACEATTACKER", "", "", 0, 0x0, 0},
    {TokenScope::Target, "OWNER.TIMESINCESPACEDEFENDER", "", "", 0, 0x0, 0},
    {TokenScope::Target, "RETAINSRESIDUALINFLUENCE", "", "", 0, 0x0, 0},
    {TokenScope::Target, "STARBASELEVEL", "", "", 0, 0x0, 0},
    {TokenScope::Target, "STARBASELEVELUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Target, "STORYTRIGGER", "", "", 0, 0x0, 0},
    {TokenScope::Target, "STRUCTURECOUNT", "T:STRUCTURECOUNT", "", 2, 0x0, 0},
    {TokenScope::Target, "TARGETPLAYERID", "", "", 0, 0x0, 0},
    {TokenScope::Target, "TARGETPOLITICALCONTROL", "", "", 0, 0x0, 0},
    {TokenScope::Target, "TIMESINCECONVERSION", "", "", 0, 0x0, 0},
    {TokenScope::Target, "TIMESINCECORRUPTIONCHANGE", "", "", 0, 0x0, 0},
    {TokenScope::Target, "TIMESINCEGROUNDCONFLICT", "", "", 0, 0x0, 0},
    {TokenScope::Target, "TIMESINCESPACECONFLICT", "", "", 0, 0x0, 0},
    {TokenScope::Target, "TRADEROUTES", "T:TRADEROUTES", "", kLifeForever, 0x0, 0},
    {TokenScope::Target, "TYPE.ISTYPE", "", "", 0, 0x0, 0},
    {TokenScope::Target, "TYPE.TOKEN", "", "", 0, 0x0, 0},
    // Target.EnemyForce / Target.FriendlyForce (resolve_force, the same evaluator for both sides).
    {TokenScope::Force, "ANTISTEALTHEFFECTIVENESS", "", "", 0, 0x0, 0},
    {TokenScope::Force, "GROUNDBASETOTALUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Force, "GROUNDTOTAL", "PF:E.GROUNDTOTAL", "PF:F.GROUNDTOTAL", 15, 0x80, 3},
    {TokenScope::Force, "GROUNDTOTAL.TIMELASTSEEN", "", "", 0, 0x0, 0},
    {TokenScope::Force, "GROUNDTOTAL.TIMELASTSEENUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Force, "GROUNDTOTALNBPTM", "PF:E.GROUNDTOTALNBPTM", "PF:F.GROUNDTOTALNBPTM", 15, 0x80, 6},
    {TokenScope::Force, "GROUNDTOTALNBTD", "PF:E.GROUNDTOTALNBTD", "PF:F.GROUNDTOTALNBTD", 15, 0x80, 5},
    {TokenScope::Force, "GROUNDTOTALNBTT", "PF:E.GROUNDTOTALNBTT", "PF:F.GROUNDTOTALNBTT", 15, 0x80, 7},
    {TokenScope::Force, "GROUNDTOTALUNNORMALIZED", "PF:E.GROUND", "PF:F.GROUND", 15, 0x80, 1},
    {TokenScope::Force, "HASGROUNDFORCE", "PF:E.HASGROUND", "PF:F.HASGROUND", 7, 0x80, 12},
    {TokenScope::Force, "HASGROUNDUNITSBITFIELD", "PF:E.HASGROUNDUNITSBITFIELD", "PF:F.HASGROUNDUNITSBITFIELD", 13, 0x80, 14},
    {TokenScope::Force, "HASNEARBYGROUNDFORCE", "PF:E.HASNEARBYGROUNDFORCE", "PF:F.HASNEARBYGROUNDFORCE", 11, 0x0, 0},
    {TokenScope::Force, "HASNEARBYSPACEFORCE", "PF:E.HASNEARBYSPACEFORCE", "PF:F.HASNEARBYSPACEFORCE", 11, 0x0, 0},
    {TokenScope::Force, "HASSPACEFORCE", "PF:E.HASSPACE", "PF:F.HASSPACE", 7, 0x10, 11},
    {TokenScope::Force, "HASSPACEUNITSBITFIELD", "PF:E.HASSPACEUNITSBITFIELD", "PF:F.HASSPACEUNITSBITFIELD", 13, 0x10, 13},
    {TokenScope::Force, "MAINTENANCE", "PF:E.MAINT", "PF:F.MAINT", 15, 0x0, 0},
    {TokenScope::Force, "MAINTENANCEUNNORMALIZED", "PF:E.MAINTUNN", "PF:F.MAINTUNN", 15, 0x0, 0},
    {TokenScope::Force, "NEARBYGROUNDTOTAL", "PF:E.NEARBYGROUNDTOTAL", "PF:F.NEARBYGROUNDTOTAL", 30, 0x0, 0},
    {TokenScope::Force, "NEARBYSPACETOTAL", "PF:E.NEARBYSPACETOTAL", "PF:F.NEARBYSPACETOTAL", 30, 0x0, 0},
    {TokenScope::Force, "SPACETOTAL", "PF:E.SPACETOTAL", "PF:F.SPACETOTAL", 15, 0x20, 4},
    {TokenScope::Force, "SPACETOTAL.TIMELASTSEEN", "", "", 0, 0x0, 0},
    {TokenScope::Force, "SPACETOTAL.TIMELASTSEENUNNORMALIZED", "", "", 0, 0x0, 0},
    {TokenScope::Force, "SPACETOTALNBPTM", "PF:E.SPACETOTALNBPTM", "PF:F.SPACETOTALNBPTM", 15, 0x20, 9},
    {TokenScope::Force, "SPACETOTALNBTD", "PF:E.SPACETOTALNBTD", "PF:F.SPACETOTALNBTD", 15, 0x20, 8},
    {TokenScope::Force, "SPACETOTALNBTT", "PF:E.SPACETOTALNBTT", "PF:F.SPACETOTALNBTT", 15, 0x20, 10},
    {TokenScope::Force, "SPACETOTALUNNORMALIZED", "PF:E.SPACE", "PF:F.SPACE", 15, 0x20, 2},
    {TokenScope::Force, "STARBASETOTALUNNORMALIZED", "", "", 0, 0x0, 0},
    // Game (resolve_game).
    {TokenScope::Game, "AGE", "", "", 0, 0x0, 0},
    {TokenScope::Game, "ENEMYFORCE.GROUNDTOTALUNNORMALIZED", "G:E.GROUND", "", 30, 0x0, 0},
    {TokenScope::Game, "ENEMYFORCE.PERTARGETMAXGROUNDFORCE", "G:E.MAXGROUND", "", 30, 0x0, 0},
    {TokenScope::Game, "ENEMYFORCE.PERTARGETMAXSPACEFORCE", "G:E.MAXSPACE", "", 30, 0x0, 0},
    {TokenScope::Game, "ENEMYFORCE.SPACETOTALUNNORMALIZED", "G:E.SPACE", "", 30, 0x0, 0},
    {TokenScope::Game, "FRIENDLYFORCE.GROUNDTOTALUNNORMALIZED", "G:F.GROUND", "", 30, 0x0, 0},
    {TokenScope::Game, "FRIENDLYFORCE.PERTARGETMAXGROUNDFORCE", "G:F.MAXGROUND", "", 30, 0x0, 0},
    {TokenScope::Game, "FRIENDLYFORCE.PERTARGETMAXSPACEFORCE", "G:F.MAXSPACE", "", 30, 0x0, 0},
    {TokenScope::Game, "FRIENDLYFORCE.SPACETOTALUNNORMALIZED", "G:F.SPACE", "", 30, 0x0, 0},
    {TokenScope::Game, "INTERVENTIONSENABLED", "", "", 0, 0x0, 0},
    {TokenScope::Game, "ISCAMPAIGNGAME", "", "", 0, 0x0, 0},
    {TokenScope::Game, "ISLANDCONTROLGAME", "", "", 0, 0x0, 0},
    {TokenScope::Game, "ISSETUPPHASE", "", "", 0, 0x0, 0},
    {TokenScope::Game, "ISSTORYCAMPAIGN", "", "", 0, 0x0, 0},
    {TokenScope::Game, "PLANETSCORRUPTED", "G:PLANETSCORRUPTED", "", 7, 0x0, 0},
    {TokenScope::Game, "PLANETSCORRUPTEDUNNORMALIZED", "G:PLANETSCORRUPTEDUNNORMALIZED", "", 7, 0x0, 0},
    {TokenScope::Game, "TIMELINE", "", "", 0, 0x0, 0},
};
// Sorted by (scope, path), so a runtime path is found by binary search; keys unique; every fogged row cached.
constexpr bool token_specs_valid() {
    for (size_t i = 0; i < std::size(kTokenSpecs); ++i) {
        const TokenSpec& a = kTokenSpecs[i];
        if (i > 0) {
            const TokenSpec& b = kTokenSpecs[i - 1];
            if (b.scope > a.scope || (b.scope == a.scope && !(b.path < a.path))) return false;
        }
        if ((a.key.empty()) != (a.life == 0)) return false;
        // a Force row has both side keys or neither; other rows have no friendly key
        if (a.scope == TokenScope::Force ? a.key.empty() != a.key_f.empty() : !a.key_f.empty()) return false;
        // a fogged row: one mask bit, a cache key, a Target (planet evaluator) or Force row, a recompute place of its own
        if ((a.fog != 0) != (a.fog_order != 0)) return false;
        if (a.fog != 0 && (a.key.empty() || (a.fog & (a.fog - 1)) != 0 || (a.scope != TokenScope::Target && a.scope != TokenScope::Force)))
            return false;
        for (size_t j = 0; j < i; ++j) {
            const TokenSpec& b = kTokenSpecs[j];
            for (const std::string_view k : {a.key, a.key_f})
                if (!k.empty() && (b.key == k || b.key_f == k)) return false;
            if (a.fog != 0 && b.fog != 0 && b.scope == a.scope && b.fog_order == a.fog_order) return false;
        }
        if (!a.key_f.empty() && a.key_f == a.key) return false;
    }
    return true;
}
static_assert(token_specs_valid(), "kTokenSpecs: unsorted, a duplicate key or fog_order, or a malformed (fogged) row");
consteval size_t token_spec_index(TokenScope scope, std::string_view path) {
    for (size_t i = 0; i < std::size(kTokenSpecs); ++i)
        if (kTokenSpecs[i].scope == scope && kTokenSpecs[i].path == path) return i;
    throw "kTokenSpecs has no row for this path";  // a compile error: the call is a constant expression
}
// The row of a literal path, found at compile time.
consteval const TokenSpec& token_spec(TokenScope scope, std::string_view path) { return kTokenSpecs[token_spec_index(scope, path)]; }
// The row of a runtime path (nullptr: none).
const TokenSpec* spec_of(TokenScope scope, std::string_view path) {
    const auto* it = std::lower_bound(std::begin(kTokenSpecs), std::end(kTokenSpecs), std::pair(scope, path),
                                      [](const TokenSpec& t, const std::pair<TokenScope, std::string_view>& v) {
                                          return t.scope < v.first || (t.scope == v.first && t.path < v.second);
                                      });
    return it != std::end(kTokenSpecs) && it->scope == scope && it->path == path ? it : nullptr;
}

std::vector<std::string_view> param_texts(std::span<const Param> params, std::string_view name) {
    std::vector<std::string_view> out;
    for (const Param& p : params)
        if (ai_iequal(p.name, name)) {
            if (p.value.kind == ParamValue::Kind::Enum)
                for (const std::string& e : p.value.enum_values) out.emplace_back(e);
            else if (p.value.kind != ParamValue::Kind::Number)
                out.emplace_back(p.value.text);
        }
    return out;
}
bool has_param(std::span<const Param> params, std::string_view name) {
    for (const Param& p : params)
        if (ai_iequal(p.name, name)) return true;
    return false;
}
bool param_number(std::span<const Param> params, std::string_view name, double& out) {
    for (const Param& p : params)
        if (ai_iequal(p.name, name) && p.value.kind == ParamValue::Kind::Number) {
            out = p.value.number;
            return true;
        }
    return false;
}
// Parameter_Category as a GameObjectCategoryType mask, read with 0x5f4780 (a raw qword) [H]: a `Type[...]` literal carries
// the value its converter gave when the equation was built (A2I_TOKENS_RE §3.1; with A2J t07 that converter may come from
// Data\XML\Enum), so it is used as is; a "#<hex>" text is a raw mask (the binding 0x5f2430 makes,
// GalacticSimTokenResolver::enemy_force); any other text is looked up by name in `categories`. Numbers add nothing.
// No Parameter_Category = every bit.
uint64_t category_mask_of(std::span<const Param> params, const objects::EnumConverter* categories) {
    if (!has_param(params, "Parameter_Category")) return kAllCategories;
    uint64_t m = 0;
    for (const Param& p : params) {
        if (!ai_iequal(p.name, "Parameter_Category")) continue;
        if (p.value.kind == ParamValue::Kind::Enum) {
            m |= static_cast<uint64_t>(p.value.enum_value);
        } else if (p.value.kind != ParamValue::Kind::Number) {
            const std::string_view n = p.value.text;
            if (!n.empty() && n[0] == '#') m |= std::strtoull(std::string(n.substr(1)).c_str(), nullptr, 16);
            else m |= ai_category_bit(n, categories);
        }
    }
    return m;
}
std::string mask_text(uint64_t m) {
    char b[24];
    std::snprintf(b, sizeof b, "#%llx", static_cast<unsigned long long>(m));
    return b;
}
// The cache key of a parameter set (AI_GALACTIC_TOKENS §9.9 [H]: equality 0x5f3990 = the same number of bindings, each with
// an equal binding of the same token; order-free): one "NAME=value" part per parameter, sorted. Numbers exactly (%.17g);
// texts upper-case [port: the original compares strings byte by byte]. `category_as_mask`: Parameter_Category is the 64-bit
// mask value (type 10, read by the force leaves), so an equation's {Parameter_Category = ...} and 0x5f2430's mask are the
// same key when the masks are equal.
std::string param_key(std::span<const Param> params, bool category_as_mask, const objects::EnumConverter* categories) {
    std::vector<std::string> parts;
    parts.reserve(params.size());
    for (const Param& p : params) {
        std::string k = ai_upper_copy(p.name);
        k += '=';
        if (category_as_mask && ai_iequal(p.name, "Parameter_Category")) {
            k += mask_text(category_mask_of(std::span<const Param>(&p, 1), categories));
        } else {
            switch (p.value.kind) {
                case ParamValue::Kind::Number: {
                    char b[40];
                    std::snprintf(b, sizeof b, "%.17g", p.value.number);
                    k += b;
                    break;
                }
                case ParamValue::Kind::Enum:
                    k += ai_upper_copy(p.value.text);
                    for (const std::string& e : p.value.enum_values) (k += '|') += ai_upper_copy(e);
                    break;
                default: k += ai_upper_copy(p.value.text); break;
            }
        }
        parts.push_back(std::move(k));
    }
    std::sort(parts.begin(), parts.end());
    std::string out;
    for (const std::string& s : parts) (out += s) += ';';
    return out;
}

// param_key behind a per-thread memo: a perception equation hands the same parameter span to its leaf on every
// evaluation, and building the key (upper-case copies, %.17g, a sort) was most of a leaf-cache hit (Thrawn's Revenge:
// ~170 IsConnectedTo leaves per Is_Connected_To_Enemy, a free-store burst of seconds). An entry is used only when the
// span, the mode and the converter match and the parameters still equal the copy it was built from, so a reused span
// with other contents builds its own key. Pure function of the parameters: the key, the cache and its CRC are unchanged.
// `id` (when given): the key's number (GalacticSimTokenResolver::params_id).
const std::string& param_key_memo(std::span<const Param> params, bool category_as_mask, const objects::EnumConverter* categories,
                                  uint32_t* id = nullptr) {
    struct Entry {
        const Param* data = nullptr;
        size_t size = 0;
        bool category_as_mask = false;
        const objects::EnumConverter* categories = nullptr;
        std::vector<Param> copy;
        std::string key;
        uint32_t id = 0;
    };
    // limit: guard memo slots per thread for parameter keys; a collision only recomputes the key. Sized for a large
    // mod's working set (Thrawn's Revenge: ~170 spans in Is_Connected_To_Enemy alone): at 256 the slots evicted each
    // other and most leaves rebuilt their key.
    constexpr size_t kSlots = 4096;
    thread_local std::vector<Entry> memo(kSlots);
    const auto same = [](const Param& a, const Param& b) {
        return a.name == b.name && a.value.kind == b.value.kind && std::bit_cast<uint64_t>(a.value.number) == std::bit_cast<uint64_t>(b.value.number) &&
               a.value.text == b.value.text && a.value.enum_values == b.value.enum_values && a.value.enum_value == b.value.enum_value;
    };
    const uint64_t h = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(params.data())) ^ params.size()) * 0x9E3779B97F4A7C15ull;
    Entry& e = memo[static_cast<size_t>(h >> 52) % kSlots];  // the product's top 12 bits
    if (e.data == params.data() && e.size == params.size() && e.category_as_mask == category_as_mask && e.categories == categories &&
        std::equal(params.begin(), params.end(), e.copy.begin(), e.copy.end(), same)) {
        if (id) *id = e.id;
        return e.key;
    }
    e.key = param_key(params, category_as_mask, categories);
    e.id = GalacticSimTokenResolver::params_id(e.key);
    if (id) *id = e.id;
    e.copy.assign(params.begin(), params.end());
    e.data = params.data();
    e.size = params.size();
    e.category_as_mask = category_as_mask;
    e.categories = categories;
    return e.key;
}

// q6 t18 (§9.9): every fog mask M of a cached fogged leaf (single bits).
constexpr uint32_t fogged_bits() {
    uint32_t m = 0;
    for (const TokenSpec& t : kTokenSpecs) m |= t.fog;
    return m;
}
constexpr uint32_t kFoggedBits = fogged_bits();
static_assert(kFoggedBits == (0x200u | 0x80u | 0x20u | 0x10u | 0x8u));
// limit: retail AI_GALACTIC_TOKENS §9.9 (0x65ac40: +0xA8 < 0x65)
constexpr size_t kRecomputeMaxEntries = 100;                              // node +0xA8 < 0x65
double b2d(bool b) { return b ? 1.0 : 0.0; }
// Normalisation rule of the suffix leaves [H]: num 0 -> 0; num <= den -> num/den (>= 0); else 1.
double normalise(double num, double den) {
    if (num == 0.0) return 0.0;
    if (num <= den) return std::clamp(num / den, 0.0, 1.0);
    return 1.0;
}

bool space_kind(gal::UnitKind k) { return k == gal::UnitKind::SpaceUnit || k == gal::UnitKind::Squadron; }
bool ground_kind(gal::UnitKind k) { return k == gal::UnitKind::GroundUnit; }

}  // namespace

// ================================================================ buildability mirror

bool galactic_ai_player_can_build(const gal::GalacticSim& sim, int32_t player, uint32_t type) {
    const auto& rules = sim.rules();
    if (type >= rules.types.size() || player < 0 || static_cast<size_t>(player) >= sim.players().size()) return false;
    const gal::TypeInfo& t = rules.types[type];
    if (t.build_cost <= 0) return false;
    // Story DISABLE_BUILDABLE (production-disabled list 0x282510, REMAINING_GAPS §1.5) [port: also for team picks].
    if (sim.production_disabled(player, type)) return false;
    if (!t.affiliation.empty()) {
        const uint32_t f = sim.players()[static_cast<size_t>(player)].faction;
        if (std::find(t.affiliation.begin(), t.affiliation.end(), f) == t.affiliation.end()) return false;
    }
    return t.tech_level <= sim.players()[static_cast<size_t>(player)].tech_level;
}

bool galactic_ai_can_build(const gal::GalacticSim& sim, int32_t player, uint32_t type, PlanetIndex p) {
    // GalacticSim::buildable = cost >= 1, a queue kind and GalacticSim::build_check (buildability 0x2804d0 in the
    // STRATEGIC_GAPS §1.3 order: next starbase level, surface, Required_Special_Structures OR groups, ...; credits
    // not checked). The former AI-side copies of those rules are gone (OI ai follow-up).
    return sim.buildable(p, player, type);
}

// ================================================================ delivery path class (REMAINING_GAPS §6.2)

int galactic_ai_delivery_mode(bool stealth_company, bool task_flag_da) {
    if (stealth_company) return static_cast<int>(Reachability::Any);
    return static_cast<int>(task_flag_da ? Reachability::EnemyUndefended : Reachability::EnemyDestination);
}

std::vector<uint8_t> galactic_ai_delivery_flood(const gal::GalacticSim& sim, int32_t owner, PlanetIndex from, int mode,
                                                const gal::Bitset* dangerous) {
    const size_t n = sim.planets().size();
    std::vector<uint8_t> r(n, 0);
    const gal::PlanetGraph& g = sim.graph();
    if (from >= n || !sim.planets()[from].is_planet || !g.included(from) || owner < 0 ||
        static_cast<size_t>(owner) >= sim.players().size())
        return r;
    // The flood 0x3f12e0 under the corrected AI request flags (FIXPASS_GALACTIC §1.4, ai_reach_flood). Request flags 0
    // and 1 are equal at every AI level, so the perceived-owner bit (ai_perceived_non_neutral, which the sim's view now
    // fills with the true owner, the AI's own view overlays the remembered one) is behaviourally inert for this flood
    // for now. Danger (flags 2 / 3) reads `dangerous` (the AI's Is_Planet_Dangerous, none when null).
    gal::PlayerView view = sim.player_view(owner, true);  // flood: path rules only
    if (dangerous) view.dangerous = *dangerous;
    const PlanetIndex start[1] = {from};
    ai_reach_flood(g, view, start, mode, &r);
    r.resize(n, 0);
    return r;
}

// ================================================================ S2 snapshot

GalacticSnapshot snapshot_from_sim(const gal::GalacticSim& sim, bool ai_uses_fog_galactic) {
    // only const queries below: one auto-spy holder scan per player for every planet's visibility mask
    const gal::GalacticSim::QueryScan scan(sim);
    GalacticSnapshot s;
    const auto planets = sim.planets();
    const auto players = sim.players();
    const auto& rules = sim.rules();
    const objects::ObjectStore& st = sim.store();
    s.planet_count = static_cast<uint32_t>(planets.size());
    for (size_t p = 0; p < players.size(); ++p) {
        PerceptionPlayer pp;
        const uint32_t f = players[p].faction;
        pp.neutral = f < rules.factions.size() && rules.factions[f].is_neutral;
        pp.benefits_from_corruption = f < rules.factions.size() && rules.factions[f].benefits_from_corruption;
        pp.is_human = players[p].human;
        pp.has_ai_system = players[p].ai;
        s.players.push_back(pp);
    }
    const size_t P = players.size();
    s.relation.assign(P * P, 1);
    for (size_t a = 0; a < P; ++a)
        for (size_t b = 0; b < P; ++b) {
            if (a == b) {
                s.relation[a * P + b] = 0;
                continue;
            }
            // 0x4ad9f0 table (A2F_RE_READS §3.2 [H]): 0 friendly (self, ally), 1 enemy, 2 neutral. The port enum is Self 0,
            // Ally 1, Neutral 2, Enemy 3, so the map is explicit.
            switch (sim.relation(static_cast<int32_t>(a), static_cast<int32_t>(b))) {
                case gal::Relation::Self:
                case gal::Relation::Ally: s.relation[a * P + b] = 0; break;
                case gal::Relation::Enemy: s.relation[a * P + b] = 1; break;
                case gal::Relation::Neutral: s.relation[a * P + b] = 2; break;
            }
        }
    auto power = [&](ObjectHandle h) {
        const objects::TypeIndex t = st.type(h);
        return t < rules.types.size() ? rules.types[t].ai_combat_power : 0.0f;
    };
    s.unit_begin.push_back(0);
    s.structure_begin.push_back(0);
    for (size_t i = 0; i < planets.size(); ++i) {
        const gal::PlanetState& ps = planets[i];
        s.owner.push_back(ps.owner);
        s.political_control.push_back(ps.control);
        s.starbase_level.push_back(ps.starbase_level);
        s.starbase_power.push_back(ps.starbase && st.alive(ps.starbase) ? power(ps.starbase) : 0.0f);
        s.corruption.push_back(ps.corruption);
        for (const uint32_t f : ps.orbit) {
            if (f >= sim.fleets().size() || !sim.fleets()[f].alive) continue;
            for (const ObjectHandle u : sim.fleets()[f].contents) {
                if (!st.alive(u)) continue;
                const objects::TypeIndex t = st.type(u);
                const bool space = t < rules.types.size() && space_kind(rules.types[t].kind);
                s.units.push_back({st.owner(u), power(u), space ? UnitLayer::Space : UnitLayer::Ground});
            }
        }
        for (const ObjectHandle u : ps.surface)
            if (st.alive(u)) s.units.push_back({st.owner(u), power(u), UnitLayer::Ground});
        s.unit_begin.push_back(static_cast<uint32_t>(s.units.size()));
        for (const ObjectHandle u : ps.structures)
            if (st.alive(u)) s.structure_power.push_back(power(u));
        s.structure_begin.push_back(static_cast<uint32_t>(s.structure_power.size()));
    }
    // AIUsesFogOfWarGalactic (GC +0x2EC; shipped False => the AI sees live values, AI_GALACTIC_TOKENS fog answer).
    s.fog_disabled = !ai_uses_fog_galactic;
    // GRC 2 visibility (GALACTIC_REVEAL_CORRUPTION §2.3): the fogged leaves of an AI player follow the presence level
    // the sim signals with 0xE for that player (0xFFFFFFFF when it owns the planet); spies and story entries do not enter
    // the signal [M: the signal carries the presence value only]. Only read while fog is on, so only built then.
    if (ai_uses_fog_galactic) {
        s.visibility.assign(players.size(), {});
        for (size_t p = 0; p < players.size(); ++p) {
            if (!players[p].ai) continue;
            std::vector<uint32_t>& row = s.visibility[p];
            row.resize(planets.size());
            for (size_t i = 0; i < planets.size(); ++i)
                row[i] = sim.visibility_sources(static_cast<PlanetIndex>(i), static_cast<int32_t>(p)).presence;
        }
    }
    // The LOCAL player's folded mask (PD +0x1A8) bits the non-AI branches read: 0x1 ownership visible (passability),
    // 0x10 orbiting units visible (danger). No local player (all AI): left empty = visible.
    if (const int32_t local = sim.local_player(); local >= 0) {
        s.ownership_visible = galactic::Bitset(planets.size());
        s.local_orbit_visible = galactic::Bitset(planets.size());
        for (size_t i = 0; i < planets.size(); ++i) {
            const uint32_t m = sim.visibility_mask(static_cast<PlanetIndex>(i), local);
            s.ownership_visible.set(i, (m & gal::kVisPlanetOwnership) != 0);
            s.local_orbit_visible.set(i, (m & gal::kVisFleetPresence) != 0);
        }
    }
    // LOCAL reveal state (GALACTIC_REVEAL_CORRUPTION 1.1): Is_Planet_Revealed takes no player, so the AI reads the
    // local human's bytes. Multiplayer is not modelled by the sim.
    s.planet_auto_reveal = sim.planet_auto_reveal();
    s.revealed = galactic::Bitset(planets.size());
    s.hidden = galactic::Bitset(planets.size());
    for (size_t i = 0; i < planets.size(); ++i) {
        s.revealed.set(i, sim.planet_revealed_raw(static_cast<PlanetIndex>(i)));
        s.hidden.set(i, !planets[i].is_planet || planets[i].hidden);  // no data pack / hidden byte +0x2E0
    }
    return s;
}

// ================================================================ resolver

GalacticSimTokenResolver::GalacticSimTokenResolver(const gal::GalacticSim& sim, std::span<const GalacticAiTypeInfo> types,
                                                   Hooks hooks)
    : sim_(&sim), types_(types), hooks_(std::move(hooks)) {}

uint32_t GalacticSimTokenResolver::params_id(const std::string& key) {
    if (key.empty()) return 0;
    static std::mutex mu;
    static std::unordered_map<std::string, uint32_t> ids;
    std::lock_guard<std::mutex> lock(mu);
    return ids.try_emplace(key, static_cast<uint32_t>(ids.size() + 1)).first->second;
}

void GalacticSimTokenResolver::index_all() {
    index_.clear();
    index_.reserve(cache_.size());
    for (auto& node : cache_) index_.emplace(LeafIndexKey{node.first.leaf, node.first.inst, node.first.self, params_id(node.first.params)}, &node);
}

size_t GalacticSimTokenResolver::LeafIndexHash::operator()(const LeafIndexKey& k) const {
    // the leaf name's length and its first and last 8 bytes (the leaves of one root share a prefix and end apart; equal
    // hashes compare the whole key anyway): every lookup hashes, so not a loop over the name
    const std::string_view s = k.leaf;
    const auto load8 = [](const char* p) {  // a fixed 8-byte copy: one load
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
    h ^= h >> 31;
    h ^= static_cast<uint32_t>(k.inst) + 0x7F4A7C159E3779B9ull + (h << 6) + (h >> 2);
    h ^= (static_cast<uint64_t>(static_cast<uint32_t>(k.self)) << 32 | k.params) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return static_cast<size_t>(h ^ (h >> 29));
}

void GalacticSimTokenResolver::clear_cache() {
    std::lock_guard<std::shared_mutex> lock(mu_);
    cache_.clear();
    dirty_.clear();
    index_.clear();
    ++epoch_;
}

namespace {
thread_local bool t_cache_uncounted = false;  // GalacticSimTokenResolver::Uncounted
thread_local uint64_t t_leaf_reads = 0;  // top-level cached leaf reads under a probe (evaluate_function's hit credit)
}  // namespace
GalacticSimTokenResolver::Uncounted::Uncounted() : prev_(t_cache_uncounted) { t_cache_uncounted = true; }
GalacticSimTokenResolver::Uncounted::~Uncounted() { t_cache_uncounted = prev_; }

namespace {
thread_local bool* t_probe = nullptr;      // the live CachedProbe's flag
thread_local bool* t_token_cached = nullptr;  // resolve(): set when the token's own leaf is a cached one
thread_local int32_t t_leaf_depth = 0;     // leaf() computes in progress (a nested leaf is part of its parent's value)
}  // namespace
GalacticSimTokenResolver::CachedProbe::CachedProbe() : prev_(t_probe) { t_probe = &all_; }
GalacticSimTokenResolver::CachedProbe::~CachedProbe() {
    t_probe = prev_;
    if (prev_ && !all_) *prev_ = false;
}

uint64_t GalacticSimTokenResolver::cache_hits() const {
    return hits_.load(std::memory_order_relaxed);
}

// Planet evaluator neighbours (0x661da0) [H]: every other planet within GC+0x108 (3-D) or joined by a campaign trade route
// (0x3f7b30: the planet's trade-route list, docs/re/PLANET_TRADE_ROUTE_LIST.md).
void GalacticSimTokenResolver::build_neighbours() {
    const auto planets = sim_->planets();
    const GalaxyMap& m = sim_->map();
    const size_t n = planets.size();
    neighbours_.assign(n, {});
    for (size_t i = 0; i < n; ++i) {
        if (!planets[i].is_planet) continue;
        for (size_t j = 0; j < n; ++j) {
            if (j == i || !planets[j].is_planet) continue;
            const double dx = static_cast<double>(planets[i].position.x) - planets[j].position.x;
            const double dy = static_cast<double>(planets[i].position.y) - planets[j].position.y;
            const double dz = static_cast<double>(planets[i].position.z) - planets[j].position.z;
            bool near = std::sqrt(dx * dx + dy * dy + dz * dz) <= fleet_distance(*sim_);
            for (const uint32_t rt : planets[i].links)
                near = near || (rt < m.routes.size() && ((m.routes.point_a[rt] == i && m.routes.point_b[rt] == j) ||
                                                        (m.routes.point_b[rt] == i && m.routes.point_a[rt] == j)));
            if (near) neighbours_[i].push_back(static_cast<uint32_t>(j));
        }
    }
}

void GalacticSimTokenResolver::refresh(int32_t frame, int64_t logic_frame) {
    ++epoch_;  // CachedProbe: entries may change here
    frame_ = frame;
    logic_frame_ = logic_frame >= 0 ? static_cast<int32_t>(logic_frame) : frame;
    for (std::vector<int32_t>& s : player_stamps_)
        if (s.size() < sim_->players().size()) s.resize(sim_->players().size(), -1);
    const auto planets = sim_->planets();
    const size_t n = planets.size();
    bool setup = false;
    if (neighbours_.size() != n) {
        setup = true;
        build_neighbours();
        stamp_space_.assign(n, -1);
        stamp_ground_.assign(n, -1);
        stamp_conversion_.assign(n, -1);
        stamp_corruption_.assign(n, 0);  // D+0x2F0 [M: starts at frame 0]
        last_owner_.assign(n, gal::kNoPlayer);
        last_corruption_.assign(n, gal::kCorruptionNone);
        last_battle_.assign(n, 0);
        for (size_t i = 0; i < n; ++i) {
            last_owner_[i] = planets[i].owner;
            last_corruption_[i] = planets[i].corruption;
        }
    }
    // Event stamps: 0x1A conversion here [H]; 0x12 space / 0x14 ground conflict in observe_conflicts.
    const objects::ObjectStore& st = sim_->store();
    std::vector<uint8_t> owner_changed(n, 0);
    for (size_t i = 0; i < n; ++i) {
        const gal::PlanetState& ps = planets[i];
        if (ps.owner != last_owner_[i]) {
            stamp_conversion_[i] = frame;
            last_owner_[i] = ps.owner;
            owner_changed[i] = 1;
        }
        if (ps.corruption != last_corruption_[i]) {
            stamp_corruption_[i] = frame;
            last_corruption_[i] = ps.corruption;
        }
        // bkg3 t04 (AI_GALACTIC_TOKENS §8.2 [H]): signals 0x12 / 0x14 are raised at battle END (0x2a7580), so the space and
        // ground stamps are written from the conflict log (observe_conflicts), not from the conflict flag's rising edge
        // (which a battle resolved inside one galactic tick never shows: the stamps stayed at 'never' in headless runs).
        const uint8_t battle = ps.in_battle ? 1 : 0;
        last_battle_[i] = battle;
    }
    // q6 t18 (AI_GALACTIC_TOKENS §9.9): the presence fold's visibility signal 0xE, planet order, players in id order:
    //   * galaxy setup (0x295cf0 -> 0x2b5a30, the first refresh): every planet, every AI player;
    //   * a planet owner change (0x3fb040): every AI player;
    //   * units landing (0x4f3430 / 0x4f40c0): the owner of each unit new on the surface since the last refresh [M: a unit
    //     spawned on the surface counts too; the port has no landing signal].
    // The port reads the state once per frame (before the AI services), so several events of one frame are one signal.
    if (last_surface_.size() != n) last_surface_.assign(n, {});
    const size_t pn = sim_->players().size();
    std::vector<int32_t> now_surface;
    std::vector<uint8_t> landed(pn, 0);
    for (size_t i = 0; i < n; ++i) {
        now_surface.clear();
        for (const ObjectHandle u : planets[i].surface)
            if (st.alive(u)) now_surface.push_back(st.id(u));
        std::sort(now_surface.begin(), now_surface.end());
        std::fill(landed.begin(), landed.end(), uint8_t{0});
        bool any_landed = false;
        if (!setup) {
            const std::vector<int32_t>& before = last_surface_[i];
            for (const ObjectHandle u : planets[i].surface) {
                if (!st.alive(u) || std::binary_search(before.begin(), before.end(), st.id(u))) continue;
                const int32_t o = st.owner(u);
                if (o >= 0 && static_cast<size_t>(o) < pn) {
                    landed[static_cast<size_t>(o)] = 1;
                    any_landed = true;
                }
            }
        }
        last_surface_[i] = now_surface;
        if (!planets[i].is_planet) continue;
        const auto pi = static_cast<PlanetIndex>(i);
        if (setup || owner_changed[i]) {
            for (size_t q = 0; q < pn; ++q) raise_presence(pi, static_cast<int32_t>(q));
        } else if (any_landed) {
            for (size_t q = 0; q < pn; ++q)
                if (landed[q]) raise_presence(pi, static_cast<int32_t>(q));
        }
    }
}

// ---------------------------------------------------------------- player conflict stamps (§8.2)

void GalacticSimTokenResolver::stamp_players(bool space, int32_t attacker, int32_t defender, int32_t now) {
    // Listener 0x66d490 [H]: the evaluator's player id == the record's defender -> defender stamp; else == the attacker ->
    // attacker stamp. Every player has its own evaluator, so each player of the record gets its own role's stamp.
    std::vector<int32_t>& def = player_stamps_[space ? 0u : 2u];
    std::vector<int32_t>& att = player_stamps_[space ? 1u : 3u];
    const size_t n = sim_->players().size();
    if (def.size() < n) def.resize(n, -1);
    if (att.size() < n) att.resize(n, -1);
    for (size_t p = 0; p < n; ++p) {
        const auto id = static_cast<int32_t>(p);
        if (id == defender) def[p] = now;
        else if (id == attacker) att[p] = now;
    }
}

int32_t GalacticSimTokenResolver::player_stamp(int which, int32_t player) const {
    if (which < 0 || which > 3 || player < 0) return -1;
    const std::vector<int32_t>& s = player_stamps_[static_cast<size_t>(which)];
    return static_cast<size_t>(player) < s.size() ? s[static_cast<size_t>(player)] : -1;
}

void GalacticSimTokenResolver::observe_conflicts(const gal::ConflictManager& cm, int32_t now) {
    ++epoch_;  // CachedProbe: entries may change here
    const std::vector<gal::ConflictLogEntry>& log = cm.log();
    // A version-1 image (no observer state) or a log shorter than the position seen: re-synchronise without stamping.
    if (conflict_log_seen_ == kLogUnseen || conflict_log_seen_ > log.size()) conflict_log_seen_ = static_cast<uint32_t>(log.size());
    const auto same = [](const ObservedConflict& a, uint8_t kind, uint32_t planet, int32_t att, int32_t def) {
        return a.valid && a.kind == kind && a.planet == planet && a.attacker == att && a.defender == def;
    };
    constexpr auto kSpace = static_cast<uint8_t>(gal::ConflictKind::Space);
    constexpr auto kLand = static_cast<uint8_t>(gal::ConflictKind::Land);
    // q6 t18 (AI_GALACTIC_TOKENS §9.9 items 2-3): the conflict services' own 0xE signals to the record's attacker when it has
    // an AI system: space state 4 -> mask 0x70, land state -1 -> mask 0x180 [M: a land head's state -1 also runs for a drop].
    const auto conflict_signal = [this](bool space, uint32_t planet, int32_t attacker) {
        const auto players = sim_->players();
        if (attacker < 0 || static_cast<size_t>(attacker) >= players.size() || !players[static_cast<size_t>(attacker)].ai) return;
        visibility_event(static_cast<PlanetIndex>(planet), attacker, space ? 0x70u : 0x180u);
    };
    // 1. Records that left the queues since the last pass (log order).
    bool space_logged = false;
    for (size_t i = conflict_log_seen_; i < log.size(); ++i) {
        const gal::ConflictLogEntry& e = log[i];
        const auto kind = static_cast<uint8_t>(e.kind);
        // the planet's TimeSinceSpaceConflict / TimeSinceGroundConflict stamp, at the end of a battle that was
        // resolved or fought ([M] a dropped record is no battle end).
        if (e.how != 0 && e.planet != kInvalidPlanet) {
            std::vector<int32_t>& ps = e.kind == gal::ConflictKind::Space ? stamp_space_ : stamp_ground_;
            if (static_cast<size_t>(e.planet) < ps.size()) ps[static_cast<size_t>(e.planet)] = frame_;  // the clock of refresh()
        }
        const bool matched = same(active_, kind, e.planet, e.attacker, e.defender);
        const ObservedConflict seen = matched ? active_ : ObservedConflict{};
        if (matched) active_ = {};
        if (kind == kSpace) {
            space_logged = true;
            // a drop raises 0x11 itself (validation failure, before the head goes); any other end stamps only a record
            // whose start was not observed (started and ended inside one service), never a story-linked battle
            if (e.how == 0 || !(matched && (seen.space_stamped || seen.linked))) stamp_players(true, e.attacker, e.defender, now);
            if (e.how != 0 && !matched) conflict_signal(true, e.planet, e.attacker);  // passed state 4 inside one service
        } else {
            if (e.how == 1 && !(matched && (seen.ground_stamped || seen.in_battle)))
                stamp_players(false, e.attacker, e.defender, now);  // a land auto-resolve that began and ended inside one service
            if (!matched) conflict_signal(false, e.planet, e.attacker);  // its state -1 ran inside one service
        }
    }
    conflict_log_seen_ = static_cast<uint32_t>(log.size());
    // 2. The active conflict now.
    const gal::ConflictState st = cm.state();
    if (st == gal::ConflictState::Idle) {
        active_ = {};
        return;
    }
    ObservedConflict cur;
    cur.valid = true;
    if (st == gal::ConflictState::InBattle) {
        const gal::BattleRequest& rq = cm.active_request();
        cur.kind = static_cast<uint8_t>(rq.info.kind);
        cur.planet = rq.info.planet;
        cur.attacker = rq.info.attacker;
        cur.defender = rq.info.defender;
        cur.linked = rq.linked;
    } else {
        // [port] the manager does not expose its active kind: a conflict seen before keeps its kind; a new one is the
        // space head (the service runs it first) unless a space record ended in this pass or no space record is queued.
        const uint8_t kind = active_.valid ? active_.kind : (!space_logged && !cm.space_queue().empty() ? kSpace : kLand);
        const std::vector<gal::ConflictInfo>& q = kind == kSpace ? cm.space_queue() : cm.land_queue();
        if (q.empty()) {
            active_ = {};
            return;
        }
        cur.kind = kind;
        cur.planet = q.front().planet;
        cur.attacker = q.front().attacker;
        cur.defender = q.front().defender;
    }
    if (!same(active_, cur.kind, cur.planet, cur.attacker, cur.defender)) {
        active_ = cur;  // a new active conflict: state -1 -> 4 happened in this service (a linked battle bypasses it)
        if (cur.kind == kSpace && !cur.linked) {
            stamp_players(true, cur.attacker, cur.defender, now);
            active_.space_stamped = true;
        }
        if (!cur.linked) conflict_signal(cur.kind == kSpace, cur.planet, cur.attacker);
    }
    if (active_.kind == kLand) {
        if (st == gal::ConflictState::InBattle) {
            active_.in_battle = true;
        } else if ((st == gal::ConflictState::AutoSetup || st == gal::ConflictState::AutoRunning) && !active_.ground_stamped &&
                   !active_.in_battle) {
            stamp_players(false, active_.attacker, active_.defender, now);  // vf3: the land auto-resolve began
            active_.ground_stamped = true;
        }
    }
}

namespace {
bool target_path_registered(std::string_view k) {
    if (spec_of(TokenScope::Target, k)) return true;
    if (k.substr(0, 11) == "ENEMYFORCE.") return spec_of(TokenScope::Force, k.substr(11)) != nullptr;
    if (k.substr(0, 14) == "FRIENDLYFORCE.") return spec_of(TokenScope::Force, k.substr(14)) != nullptr;
    return false;
}
}  // namespace

bool GalacticSimTokenResolver::path_registered(Root root, std::string_view k) {
    switch (root) {
        case Root::Self:
        case Root::Human:
        case Root::Enemy:
            if (k.substr(0, 11) == "HOMEPLANET.") return target_path_registered(k.substr(11));
            return spec_of(TokenScope::Player, k) != nullptr;
        case Root::Target:
        case Root::Location: return target_path_registered(k);
        case Root::Game: return spec_of(TokenScope::Game, k) != nullptr;
    }
    return false;
}

std::vector<std::pair<Root, std::string>> GalacticSimTokenResolver::registered_paths() {
    std::vector<std::pair<Root, std::string>> out;
    auto add = [&out](TokenScope scope, Root root, std::string_view prefix) {
        for (const TokenSpec& t : kTokenSpecs)
            if (t.scope == scope) out.emplace_back(root, std::string(prefix) + std::string(t.path));
    };
    add(TokenScope::Player, Root::Self, "");
    add(TokenScope::Target, Root::Target, "");
    add(TokenScope::Force, Root::Target, "ENEMYFORCE.");
    add(TokenScope::Force, Root::Target, "FRIENDLYFORCE.");
    add(TokenScope::Game, Root::Game, "");
    return out;
}

std::vector<GalacticSimTokenResolver::FoggedLeaf> GalacticSimTokenResolver::fogged_leaves() {
    std::vector<FoggedLeaf> out;
    for (const TokenSpec& t : kTokenSpecs) {
        if (t.fog == 0) continue;
        if (t.scope == TokenScope::Force) {
            out.push_back({"ENEMYFORCE." + std::string(t.path), std::string(t.key), t.fog});
            out.push_back({"FRIENDLYFORCE." + std::string(t.path), std::string(t.key_f), t.fog});
        } else {
            out.push_back({std::string(t.path), std::string(t.key), t.fog});
        }
    }
    return out;
}

bool GalacticSimTokenResolver::cache_holds(std::string_view leaf, int32_t inst, int32_t self) const {
    std::lock_guard<std::shared_mutex> lock(mu_);
    CacheKey lo;
    lo.leaf = std::string(leaf);
    lo.inst = inst;
    lo.self = self;
    lo.rehash();  // no parameters: the node's first entry or later
    const auto it = cache_.lower_bound(lo);
    return it != cache_.end() && it->first.leaf == leaf && it->first.inst == inst && it->first.self == self;
}

bool GalacticSimTokenResolver::implements(Root root, std::span<const TokenId> path, const TokenTable& tokens) const {
    std::string k;
    for (const TokenId id : path) {
        if (!k.empty()) k += '.';
        k += ai_upper_copy(tokens.name(id));
    }
    return path_registered(root, k);
}

bool GalacticSimTokenResolver::resolve_script(const EvalContext& ctx, std::string_view name, std::span<const Param> params,
                                              double& out) const {
    return hooks_.script && hooks_.script(ctx, name, params, out);
}

// ---------------------------------------------------------------- evaluation helpers


struct GalacticSimTokenResolver::Impl {
    const GalacticSimTokenResolver& r;
    const EvalContext& ctx;
    const gal::GalacticSim& sim;
    const gal::GalacticRules& rules;
    const objects::ObjectStore& st;
    std::span<const gal::PlanetState> planets;
    std::span<const gal::PlayerState> players;

    // set when a handler finds no branch for the path (dispatches(); nullptr in evaluation).
    bool* unmatched = nullptr;

    Impl(const GalacticSimTokenResolver& res, const EvalContext& c)
        : r(res), ctx(c), sim(*res.sim_), rules(res.sim_->rules()), st(res.sim_->store()), planets(res.sim_->planets()),
          players(res.sim_->players()) {}

    // The end of a handler's chain: the path is not one it evaluates (a failure, as before; the probe notes it).
    bool no_path() const {
        if (unmatched) *unmatched = true;
        return false;
    }

    // ---- the leaf cache (AI_GALACTIC_TOKENS §9.9 [H]) ----
    // The node = (leaf, evaluator instance, the system's player); the entry = the parameter set. `force_leaf` /
    // `force_inst`: the node a 0xE recompute runs for (no lookup, the result is stored and re-stamped).
    const std::string* force_leaf = nullptr;
    int32_t force_inst = -1;
    template <class F>
    bool leaf(std::string_view key, int32_t inst, int32_t life, std::span<const Param> params, F&& compute, double& out) const {
        std::string pk;  // sp4a: the lookup builds only the parameter key (empty for no parameters); the leaf name is a view
        uint32_t pk_id = 0;  // its number (index_)
        if (life != 0 && t_leaf_depth == 0 && t_token_cached) *t_token_cached = true;  // CachedProbe
        bool absent = false;  // the lookup found no node: a new one is built before the exclusive lock
        if (life != 0) {
            // the memo's key is only valid until the next leaf on this thread (compute() may run one): a hit uses it at
            // once, a miss copies it below before computing.
            uint32_t pid = 0;  // the parameter key's number (0: no parameters)
            const std::string_view memo = params.empty() ? std::string_view() : std::string_view(param_key_memo(params, key.substr(0, 3) == "PF:", r.categories_, &pid));
            const bool forced = force_leaf != nullptr && *force_leaf == key && force_inst == inst;
            if (!forced) {
                bool hit = false;
                {  // a lookup only reads the cache: shared, so the batched values do not queue on it
                    std::shared_lock<std::shared_mutex> lock(r.mu_);
                    const auto ix = r.index_.find(LeafIndexKey{key, inst, ctx.self, pid});
                    const LeafCache::value_type* node = ix == r.index_.end() ? nullptr : ix->second;
                    absent = node == nullptr;
                    if (node && node->second.stamp != 0 &&
                        (life == kLifeForever ||
                         static_cast<int64_t>(r.frame_) <= static_cast<int64_t>(node->second.stamp) + static_cast<int64_t>(life) * kAiFps)) {
                        out = node->second.value;
                        hit = true;
                    }
                }
                if (hit) {
                    if (!t_cache_uncounted) r.hits_.fetch_add(1, std::memory_order_relaxed);  // counted callers are serial
                    return true;
                }
            }
            pk.assign(memo);
            pk_id = pid;
        }
        bool computed = false;
        {
            ++t_leaf_depth;  // compute() may resolve other leaves: they are part of this one's value
            struct Depth {
                ~Depth() { --t_leaf_depth; }
            } depth;
            computed = compute(out);
        }
        if (!computed) return false;  // failures are never cached
        if (life != 0) {
            // A new key's node (its strings and parameters) is allocated here, outside the exclusive lock the batched
            // values share; under the lock it is spliced in (no allocation), or dropped after the lock when another
            // thread stored the key first.
            LeafCache::node_type fresh_node;
            const auto build = [&] {
                LeafCache one;
                CacheKey ck{std::string(key), inst, ctx.self, std::move(pk)};
                ck.rehash();
                const auto it = one.try_emplace(std::move(ck)).first;
                it->second.params.assign(params.begin(), params.end());
                return one.extract(it);
            };
            if (absent) fresh_node = build();
            std::lock_guard<std::shared_mutex> lock(r.mu_);
            // an expired node is stored again in place: the index (complete) finds it without the map's key compares
            LeafCache::value_type* node = nullptr;
            bool inserted = false;
            if (const auto ix = r.index_.find(LeafIndexKey{key, inst, ctx.self, pk_id}); ix != r.index_.end()) {
                node = ix->second;
            } else {
                if (fresh_node.empty()) fresh_node = build();
                auto res = r.cache_.insert(std::move(fresh_node));
                node = &*res.position;
                inserted = res.inserted;
                if (inserted) r.index_.emplace(LeafIndexKey{node->first.leaf, inst, ctx.self, pk_id}, node);
                else fresh_node = std::move(res.node);  // dropped with the lock released
            }
            if (inserted || node->second.crc_ready) r.dirty_.emplace_back(&node->first, &node->second);
            node->second.store(out, r.frame_);  // #152: the CRC bytes are rebuilt at the next capture
        }
        return true;
    }

    // a cached leaf whose key and lifetime come from its token spec row (`enemy` picks a Force row's side).
    template <class F>
    bool cached(const TokenSpec& spec, bool enemy, int32_t inst, std::span<const Param> params, F&& compute, double& out) const {
        return leaf(spec.key_for(enemy), inst, spec.life, params, std::forward<F>(compute), out);
    }
    // ... of a path the caller matched at run time (no row: not a path this resolver evaluates).
    template <class F>
    bool cached_path(TokenScope scope, std::string_view path, bool enemy, int32_t inst, std::span<const Param> params, F&& compute,
                     double& out) const {
        const TokenSpec* spec = spec_of(scope, path);
        if (!spec) return no_path();
        return cached(*spec, enemy, inst, params, std::forward<F>(compute), out);
    }
    bool valid_player(int32_t p) const { return p >= 0 && static_cast<size_t>(p) < players.size(); }
    bool valid_planet(int32_t p) const { return p >= 0 && static_cast<size_t>(p) < planets.size() && planets[static_cast<size_t>(p)].is_planet; }
    bool neutral(int32_t p) const {
        const uint32_t f = valid_player(p) ? players[static_cast<size_t>(p)].faction : gal::kNoIndex;
        return f < rules.factions.size() && rules.factions[f].is_neutral;
    }
    // Side filter of an owner relative to Self [H]: Enemy 0x39a4e0 (hostile), Friendly 0x39a2c0 (self or ally).
    bool side(bool enemy, int32_t owner) const {
        if (!valid_player(owner) || !valid_player(ctx.self)) return false;
        if (enemy) return sim.is_hostile(ctx.self, owner);
        return owner == ctx.self || (!sim.is_hostile(ctx.self, owner) && !neutral(owner) && !neutral(ctx.self));
    }
    uint64_t type_mask(uint32_t t) const { return t < r.types_.size() ? r.types_[t].category_mask : 0u; }
    double power(uint32_t t) const { return t < rules.types.size() ? static_cast<double>(rules.types[t].ai_combat_power) : 0.0; }
    uint64_t category_param(std::span<const Param> params) const { return category_mask_of(params, r.categories_); }
    // BudgetAllocation's key (§8.3): ai_budget_key (ai_budget.hpp), shared with the tactical leaf.
    int32_t budget_key(std::span<const Param> params) const {
        return ai_budget_key(params, r.hooks_.goal_category,
                             [this](std::string_view n) { return ai_category_bit(n, r.categories_); });
    }
    bool type_named(uint32_t t, std::span<const std::string_view> names) const {
        if (t >= rules.types.size()) return false;
        for (const std::string_view n : names)
            if (ai_iequal(rules.types[t].name, n)) return true;
        return false;
    }
    // D+0x230 = the planet type's Special_Structures_Land (+0x92C) (MaxStructureSlots; MaxGroundbaseLevel takes
    // min(5, it) [M: the D path 0x4b7eb0 is unread, the no-D path is type+0x92C]); not the legacy <Max_Ground_Base>
    // (0 on every shipped planet). Tag absent (-1) -> 5 [port] (galactic_slots.hpp, A2 f t01).
    int32_t max_ground_base(size_t p) const {
        const int32_t m = galactic_ai_ground_slot_max(sim, static_cast<PlanetIndex>(p));
        return m >= 0 ? m : 5;
    }
    int32_t max_space_base(size_t p) const {  // 0x372780: the map's Max_Space_Base, or STATISTIC_CHANGE's value (mcx6)
        return sim.max_starbase_level(static_cast<PlanetIndex>(p));
    }
    double distance(size_t a, size_t b) const {
        const double dx = static_cast<double>(planets[a].position.x) - planets[b].position.x;
        const double dy = static_cast<double>(planets[a].position.y) - planets[b].position.y;
        const double dz = static_cast<double>(planets[a].position.z) - planets[b].position.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    // ---- the AI connectivity graph (MCX4_GAL2_RE_ANSWERS Q1, 0x662b30 / 0x662c90 / 0x662140) [H] ----
    bool friendly_to(int32_t a, int32_t b) const {  // relation table entry 0: self or ally; an invalid id fails
        if (!valid_player(a) || !valid_player(b)) return false;
        const gal::Relation rel = sim.relation(a, b);
        return rel == gal::Relation::Self || rel == gal::Relation::Ally;
    }
    bool trade_linked(size_t a, size_t b) const {  // 0x3f7b30: a campaign trade route joins the pair
        const GalaxyMap& m = sim.map();
        for (const uint32_t rt : planets[a].links)
            if (rt < m.routes.size() && ((m.routes.point_a[rt] == a && m.routes.point_b[rt] == b) ||
                                         (m.routes.point_b[rt] == a && m.routes.point_a[rt] == b)))
                return true;
        return false;
    }
    // 0x662b30: the edge length for `player`'s internal (both ends held) or external (the start held) graph; -1 = no edge.
    // A planet is held when its political control is > 0 and its controller is `player` or an ally.
    float connectivity_edge(int32_t player, bool internal, size_t a, size_t b) const {
        if (a == b) return 0.0f;
        const auto held = [&](size_t i) { return planets[i].control > 0.0f && friendly_to(player, planets[i].owner); };
        if (!held(a) || (internal && !held(b))) return -1.0f;
        const float dx = planets[a].position.x - planets[b].position.x, dy = planets[a].position.y - planets[b].position.y,
                    dz = planets[a].position.z - planets[b].position.z;
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (trade_linked(a, b))  // no length limit; the divide is in double [M: the matrix element width]
            return static_cast<float>(static_cast<double>(d) / static_cast<double>(rules.constants.trade_route_movement_factor));
        return d <= sim.map().max_fleet_move_distance ? d : -1.0f;  // inclusive
    }
    // 0x662c90: the value of every planet for `player` (-1 = the planet has none). Planets in index order (the GOM order),
    // kept when they have an edge either way with another one; all-pairs shortest paths (k outermost, an entry replaced
    // when still -1 or strictly shorter, so ties keep the first path); every planet strictly inside the shortest path of
    // an ordered pair (internal: u < v only) counts 1; value = count / the largest count (0 when that is 0).
    // [port] computed when a leaf asks (cache life 15 s) instead of on each derived-owner change: retail keeps the
    // values of the last owner change, so the two differ when a planet's control crosses 0 without one.
    std::vector<double> connectivity(int32_t player, bool internal) const {
        const size_t n = planets.size();
        std::vector<double> value(n, -1.0);
        std::vector<size_t> all, nodes;
        for (size_t i = 0; i < n; ++i)
            if (planets[i].is_planet) all.push_back(i);
        for (const size_t a : all) {
            bool keep = false;
            for (size_t j = 0; j < all.size() && !keep; ++j)
                keep = all[j] != a && (connectivity_edge(player, internal, a, all[j]) >= 0.0f ||
                                       connectivity_edge(player, internal, all[j], a) >= 0.0f);
            if (keep) nodes.push_back(a);
        }
        const size_t m = nodes.size();
        std::vector<float> dist(m * m);
        std::vector<int32_t> pred(m * m, -1);
        for (size_t i = 0; i < m; ++i)
            for (size_t j = 0; j < m; ++j)
                dist[i * m + j] = internal && i > j ? dist[j * m + i] : connectivity_edge(player, internal, nodes[i], nodes[j]);
        for (size_t i = 0; i < m; ++i)
            for (size_t j = 0; j < m; ++j)
                if (dist[i * m + j] > 0.0f) pred[i * m + j] = static_cast<int32_t>(i);  // -1 (none) and 0 are no edge
        for (size_t k = 0; k < m; ++k)
            for (size_t i = 0; i < m; ++i) {
                if (!(dist[i * m + k] > 0.0f)) continue;
                for (size_t j = 0; j < m; ++j) {
                    if (!(dist[k * m + j] > 0.0f)) continue;
                    const float sum = dist[i * m + k] + dist[k * m + j];
                    float& e = dist[i * m + j];
                    if (e == -1.0f || sum < e) {
                        e = sum;
                        pred[i * m + j] = pred[k * m + j];
                    }
                }
            }
        std::vector<uint32_t> count(m, 0);
        for (size_t u = 0; u < m; ++u)
            for (size_t v = internal ? u + 1 : 0; v < m; ++v) {
                if (u == v || !(dist[u * m + v] > 0.0f)) continue;
                for (int32_t x = pred[u * m + v]; x >= 0 && static_cast<size_t>(x) != u; x = pred[u * m + static_cast<size_t>(x)])
                    ++count[static_cast<size_t>(x)];
            }
        uint32_t most = 0;
        for (const uint32_t c : count) most = std::max(most, c);
        for (size_t i = 0; i < m; ++i)
            value[nodes[i]] = most == 0 ? 0.0 : static_cast<double>(count[i]) / static_cast<double>(most);
        return value;
    }

    // Planet income, read-only (Planet_Income(P, gross = 0) 0x3f68b0 without the side effects) [port].
    double planet_income(size_t i) const { return static_cast<double>(sim.planet_income_preview(static_cast<PlanetIndex>(i))); }

    // Potential income 0x3f83b0 (A2I_TOKENS_RE §1.4) [H]: the planet's income at full political control, in float, in this
    // order: base x black-market multiplier, the force-alignment term (as Planet_Income), the political term at
    // MaximumPoliticalControl when the owner is not the neutral player, trade routes over every qualifying link whatever
    // the neighbour's owner (none when the owner is no player). No halt, ability entries, min / max clamp or siphon.
    double potential_income(size_t i) const {
        const gal::PlanetState& p = planets[i];
        if (!p.is_planet || p.type >= rules.types.size()) return 0.0;
        const gal::EconomyConstants& c = rules.constants;
        const int32_t b = p.destroyed ? rules.types[p.type].destroyed_credit_value : p.base_value;
        float sum = gal::econ::income_base(b, p.black_market);
        bool keep = false;
        const gal::ForceSide owner_side =
            valid_player(p.owner) && players[static_cast<size_t>(p.owner)].faction < rules.factions.size()
                ? rules.factions[players[static_cast<size_t>(p.owner)].faction].force_alignment
                : gal::ForceSide::Neutral;
        const float force = gal::econ::income_force(b, owner_side, rules.types[p.type].the_force, rules.types[p.type].force_strength,
                                                    c.credit_alignment_bonus, c.credit_alignment_penalty, &keep);
        if (keep) sum += force;
        if (p.owner != sim.neutral_player())
            sum += gal::econ::income_political(b, static_cast<float>(c.max_political_control), c.political_income_curve);  // 0x3f8483
        float gain = 0.0f;
        if (valid_player(p.owner)) {
            const GalaxyMap& m = sim.map();
            for (const uint32_t rt : p.links) {
                const PlanetIndex nb = m.routes.point_a[rt] == i ? m.routes.point_b[rt] : m.routes.point_a[rt];
                const float factor = m.routes.credit_gain_factor[rt];
                if (nb < planets.size() && planets[nb].is_planet && factor > 0.0f) gain += factor;
            }
        }
        sum += gal::econ::income_trade(b, gain);
        return static_cast<double>(sum);
    }

    // ---------------- planet force (PlanetForce 0x6dcb70) ----------------
    // Target.<side>.MaintenanceUnnormalized 0x6daf20 (A2I_TOKENS_RE §1.2) [H], lifetime 15 (fogged leaf, mask 0x40: not
    // modelled, like every fogged leaf of this resolver; AIUsesFogOfWarGalactic is False in the shipped data, so the leaf
    // is live; A2J_T07_LITERALS §4 has the fog-on rule): over the orbiting, non-moving fleets of that side, every
    // member M of type T with f = the Maintenance_Cost of M's OWNER's faction and u = T's Maintenance_Cost: skip
    // f x u = 0, btime(T, none) = 0, or a non-zero Parameter_Category (default all bits; 0 = no test) that T's
    // CategoryMask does not meet; add (double)(f x u x (cost / btime / 30)) in float.
    bool force_maintenance_unn(size_t p, bool enemy, std::span<const Param> params, double& out) const {
        const uint64_t cat = category_param(params);
        return cached(token_spec(TokenScope::Force, "MAINTENANCEUNNORMALIZED"), enemy, static_cast<int32_t>(p), params, [&](double& v) {
            v = 0.0;
            for (const uint32_t f : planets[p].orbit) {
                if (f >= sim.fleets().size()) continue;
                const gal::FleetState& fl = sim.fleets()[f];
                if (!fl.alive || fl.moving || !side(enemy, fl.owner)) continue;
                for (const ObjectHandle u : fl.contents) {
                    if (!st.alive(u)) continue;
                    const uint32_t t = st.type(u);
                    if (t >= rules.types.size()) continue;
                    const gal::TypeInfo& ti = rules.types[t];
                    const int32_t mo = st.owner(u);
                    const uint32_t fac = valid_player(mo) ? players[static_cast<size_t>(mo)].faction : gal::kNoIndex;
                    const float fm = fac < rules.factions.size() ? rules.factions[fac].maintenance_cost : 0.0f;
                    const float fu = fm * ti.maintenance_cost;
                    if (fu == 0.0f) continue;
                    const float bt = gal::econ::build_time_t0(ti.build_time_seconds, rules.constants.production_speed_factor);
                    if (bt == 0.0f) continue;
                    if (cat != 0 && (type_mask(t) & cat) == 0) continue;
                    v += static_cast<double>(fu * (static_cast<float>(ti.build_cost) / bt / static_cast<float>(kAiFps)));
                }
            }
            return true;
        }, out);
    }
    // Target.<side>.Maintenance 0x6dabc0 (A2I_TOKENS_RE §1.3) [H], lifetime 15: num = the side's MaintenanceUnnormalized
    // (no caller parameters); 0 -> 0; den = Variable_Enemy (Enemy side) / Variable_Self (Friendly side)
    // .GrossIncomeUnnormalized, its success ignored; den > 0 -> num / den, else the token fails.
    bool force_maintenance(size_t p, bool enemy, std::span<const Param> params, double& out) const {
        return cached(token_spec(TokenScope::Force, "MAINTENANCE"), enemy, static_cast<int32_t>(p), params, [&](double& v) {
            double num = 0.0;
            if (!force_maintenance_unn(p, enemy, {}, num)) return false;
            if (num == 0.0) {
                v = 0.0;
                return true;
            }
            double den = 0.0;
            if (!resolve_player(enemy ? ctx.enemy : ctx.self, "GROSSINCOMEUNNORMALIZED", {}, den)) den = 0.0;
            if (!(den > 0.0)) return false;
            v = num / den;
            return true;
        }, out);
    }
    // GroundTotalUnnormalized 0x6d95d0 / SpaceTotalUnnormalized 0x6dbd50 (live; the cache is the caller's).
    double force_raw(size_t p, bool enemy, bool space, uint64_t cat) const {
        return galactic_ai_planet_force(sim, r.types_, static_cast<PlanetIndex>(p), ctx.self, enemy, space, cat, r.categories_);
    }
    bool force_unn(size_t p, bool enemy, bool space, std::span<const Param> params, double& out) const {
        static constexpr const TokenSpec* kSpec[2] = {&token_spec(TokenScope::Force, "GROUNDTOTALUNNORMALIZED"),
                                                      &token_spec(TokenScope::Force, "SPACETOTALUNNORMALIZED")};
        return cached(*kSpec[space ? 1 : 0], enemy, static_cast<int32_t>(p), params, [&](double& v) {
            v = force_raw(p, enemy, space, category_param(params));  // the category mask on a miss only
            return true;
        }, out);
    }
    // Game.<side>.X (GameForce 0x6e3a10): Σ over the target list with the caller's params dropped; 30 s.
    bool game_force(bool enemy, bool space, bool max_of, double& out) const {
        // [enemy][space][max_of]: the Game.<side> paths this sum serves
        static constexpr const TokenSpec* kGameForce[2][2][2] = {
            {{&token_spec(TokenScope::Game, "FRIENDLYFORCE.GROUNDTOTALUNNORMALIZED"),
              &token_spec(TokenScope::Game, "FRIENDLYFORCE.PERTARGETMAXGROUNDFORCE")},
             {&token_spec(TokenScope::Game, "FRIENDLYFORCE.SPACETOTALUNNORMALIZED"),
              &token_spec(TokenScope::Game, "FRIENDLYFORCE.PERTARGETMAXSPACEFORCE")}},
            {{&token_spec(TokenScope::Game, "ENEMYFORCE.GROUNDTOTALUNNORMALIZED"),
              &token_spec(TokenScope::Game, "ENEMYFORCE.PERTARGETMAXGROUNDFORCE")},
             {&token_spec(TokenScope::Game, "ENEMYFORCE.SPACETOTALUNNORMALIZED"),
              &token_spec(TokenScope::Game, "ENEMYFORCE.PERTARGETMAXSPACEFORCE")}}};
        return cached(*kGameForce[enemy ? 1 : 0][space ? 1 : 0][max_of ? 1 : 0], true, -1, {}, [&](double& v) {
            v = 0.0;
            for (size_t p = 0; p < planets.size(); ++p) {
                if (!planets[p].is_planet) continue;
                double x = 0.0;
                if (!force_unn(p, enemy, space, {}, x)) return false;
                v = max_of ? std::max(v, x) : v + x;
            }
            return true;
        }, out);
    }
    bool has_force(size_t p, bool enemy, bool space, std::span<const Param> params, double& out) const {
        const TokenSpec& spec = space ? token_spec(TokenScope::Force, "HASSPACEFORCE") : token_spec(TokenScope::Force, "HASGROUNDFORCE");
        const std::vector<std::string_view> fac = param_texts(params, "Parameter_Faction");
        auto faction_ok = [&](int32_t owner) {
            if (fac.empty()) return true;
            const uint32_t f = valid_player(owner) ? players[static_cast<size_t>(owner)].faction : gal::kNoIndex;
            for (const std::string_view n : fac)
                if (f < rules.factions.size() && ai_iequal(rules.factions[f].name, n)) return true;
            return false;
        };
        return cached(spec, enemy, static_cast<int32_t>(p), params, [&](double& v) {
            bool any = false;
            const gal::PlanetState& ps = planets[p];
            if (space) {
                for (const uint32_t f : ps.orbit)
                    if (f < sim.fleets().size() && sim.fleets()[f].alive && !sim.fleets()[f].moving &&
                        side(enemy, sim.fleets()[f].owner) && faction_ok(sim.fleets()[f].owner))
                        any = true;
            } else {
                for (const ObjectHandle u : ps.surface)
                    if (st.alive(u) && side(enemy, st.owner(u)) && faction_ok(st.owner(u))) any = true;
            }
            v = b2d(any);
            return true;
        }, out);
    }

    bool resolve_force(size_t p, bool enemy, std::string_view k, std::span<const Param> params, double& out) const {
        auto opposite_total = [&](bool space, double& v) {
            double a = 0.0, b = 0.0;
            if (!game_force(enemy, space, false, a) || !game_force(!enemy, space, false, b)) return false;
            v = a + b;
            return true;
        };
        for (const bool space : {true, false}) {
            const std::string_view base = space ? "SPACETOTAL" : "GROUNDTOTAL";
            // k == base + suffix, without building the string (TR evaluates these leaves hundreds of times a tick)
            const auto is = [&](std::string_view suffix) { return k.size() == base.size() + suffix.size() && k.starts_with(base) && k.ends_with(suffix); };
            if (is("UNNORMALIZED")) return force_unn(p, enemy, space, params, out);
            if (is(".TIMELASTSEEN") || is(".TIMELASTSEENUNNORMALIZED")) {
                out = 0.0;  // fog off: always visible [H]
                return true;
            }
            if (is("") || is("NBTD") || is("NBPTM") || is("NBTT")) {
                return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
                    double num = 0.0, den = 0.0;
                    if (!force_unn(p, enemy, space, params, num)) return false;
                    if (is("")) {
                        if (!opposite_total(space, den)) return false;
                    } else if (is("NBTD")) {
                        if (!game_force(enemy, space, false, den)) return false;
                    } else if (is("NBPTM")) {
                        if (!game_force(enemy, space, true, den)) return false;
                    } else if (!force_unn(p, enemy, space, {}, den)) {
                        return false;
                    }
                    v = normalise(num, den);
                    return true;
                }, out);
            }
            if (k == (space ? std::string_view("NEARBYSPACETOTAL") : std::string_view("NEARBYGROUNDTOTAL"))) {
                return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
                    double a = 1.0;  // Parameter_Attenuator default 1.0 (no attenuation) [H]
                    param_number(params, "Parameter_Attenuator", a);
                    double s = 0.0;
                    auto add = [&](size_t n) {
                        double x = 0.0;
                        if (!force_unn(n, enemy, space, params, x)) return false;
                        s += (1.0 - distance(p, n) / fleet_distance(sim) * (1.0 - a)) * x;
                        return true;
                    };
                    if (!add(p)) return false;  // the force neighbour list includes the planet itself
                    for (const uint32_t n : r.neighbours_[p])
                        if (!add(n)) return false;
                    double den = 0.0;
                    if (!opposite_total(space, den)) return false;
                    if (den == 0.0) {
                        if (s != 0.0) return false;
                        v = 0.0;
                        return true;
                    }
                    v = s / den;
                    return true;
                }, out);
            }
            if (k == (space ? std::string_view("HASSPACEFORCE") : std::string_view("HASGROUNDFORCE"))) return has_force(p, enemy, space, params, out);
            if (k == (space ? std::string_view("HASNEARBYSPACEFORCE") : std::string_view("HASNEARBYGROUNDFORCE"))) {
                return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
                    double x = 0.0;
                    if (!has_force(p, enemy, space, params, x)) return false;
                    bool any = x > 0.0;
                    for (const uint32_t n : r.neighbours_[p]) {
                        if (any) break;
                        if (!has_force(n, enemy, space, params, x)) return false;
                        any = x > 0.0;
                    }
                    v = b2d(any);
                    return true;
                }, out);
            }
            if (k == (space ? std::string_view("HASSPACEUNITSBITFIELD") : std::string_view("HASGROUNDUNITSBITFIELD"))) {
                return cached_path(TokenScope::Force, k, enemy, static_cast<int32_t>(p), params, [&](double& v) {
                    const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
                    uint64_t bits = 0;
                    auto mark = [&](uint32_t t) {
                        for (size_t i = 0; i < names.size() && i < 52; ++i)
                            if (t < rules.types.size() && ai_iequal(rules.types[t].name, names[i])) bits |= uint64_t{1} << i;
                    };
                    const gal::PlanetState& ps = planets[p];
                    if (space) {
                        for (const uint32_t f : ps.orbit)
                            if (f < sim.fleets().size() && sim.fleets()[f].alive && side(enemy, sim.fleets()[f].owner))
                                for (const ObjectHandle u : sim.fleets()[f].contents)
                                    if (st.alive(u)) mark(st.type(u));
                    } else {
                        for (const ObjectHandle u : ps.surface)
                            if (st.alive(u) && side(enemy, st.owner(u))) mark(st.type(u));
                    }
                    v = static_cast<double>(bits);
                    return true;
                }, out);
            }
        }
        if (k == "MAINTENANCEUNNORMALIZED") return force_maintenance_unn(p, enemy, params, out);
        if (k == "MAINTENANCE") return force_maintenance(p, enemy, params, out);
        if (k == "STARBASETOTALUNNORMALIZED") {
            const gal::PlanetState& ps = planets[p];
            out = side(enemy, ps.owner) && ps.starbase && st.alive(ps.starbase) ? power(st.type(ps.starbase)) : 0.0;
            return true;
        }
        if (k == "GROUNDBASETOTALUNNORMALIZED") {
            // 0x6d9470 (AI_GALACTIC_TOKENS §9.12 [H]), lifetime 0 (live, not cached). No planet fails (the caller's
            // valid_planet); the planet failing the side filter -> 0.0, a success; no D -> fail [port: every planet has it].
            // Then Σ (double)(float) power over every ground structure (D+0x158) with no mask, owner or alive test [port: the
            // list holds live objects], plus 0x4b8000(D, all bits): the float sum, in list order, of the power of every
            // persisted record whose type resolves and has a non-zero category mask, widened. No Parameter_* is read.
            const gal::PlanetState& ps = planets[p];
            out = 0.0;
            if (!side(enemy, ps.owner)) return true;
            double s = 0.0;
            for (const ObjectHandle u : ps.structures)
                if (st.alive(u)) s += power(st.type(u));
            float records = 0.0f;
            for (const gal::PersistedBuiltObject& b : ps.built_objects)
                if (b.type < rules.types.size() && type_mask(b.type) != 0) records += rules.types[b.type].ai_combat_power;
            out = s + static_cast<double>(records);
            return true;
        }
        if (k == "ANTISTEALTHEFFECTIVENESS") {
            // #245 (0x6d9180, docs/re/ANTI_STEALTH_EFFECTIVENESS.md): v += p k, k *= 1 - p in double over the side's orbit
            // fleet contents, then every surface entry's members with no side filter [H]; the [port] differences (cargo
            // counted once, a member-less surface entry adding its own value) are in the note.
            const auto& sp = sim.rules().special.types;
            const auto value = [&](uint32_t t) -> double {
                // [port] no value without a positive interval: the constructor default of a missing
                // Detect_Interval_In_Seconds was not read [M], and 0 would make the union NaN.
                if (t >= sp.size() || sp[t].detection_chance < 0.0f || !(sp[t].detect_interval > 0.0f)) return 0.0;
                return static_cast<double>(sp[t].detection_chance / sp[t].detect_interval);
            };
            double v = 0.0, keep = 1.0;
            const auto add = [&](uint32_t t) {
                const double pv = value(t);
                v += pv * keep;
                keep *= 1.0 - pv;
            };
            const gal::PlanetState& ps = planets[p];
            for (const uint32_t f : ps.orbit)
                if (f < sim.fleets().size() && sim.fleets()[f].alive && side(enemy, sim.fleets()[f].owner))
                    for (const ObjectHandle u : sim.fleets()[f].contents)
                        if (st.alive(u)) add(static_cast<uint32_t>(st.type(u)));
            for (const ObjectHandle u : ps.surface) {
                if (!st.alive(u)) continue;
                const std::vector<uint32_t> members = sim.company_members(u);
                if (members.empty()) add(static_cast<uint32_t>(st.type(u)));
                for (const uint32_t t : members) add(t);
            }
            out = v;
            return true;
        }
        return no_path();  // bare EnemyForce / FriendlyForce and unknown leaves are not registered
    }

    // ---------------- target (planet) ----------------
    int32_t political_player(size_t p) const { return planets[p].owner; }  // TargetPlayerID [M: owner = control record]
    bool has_structure(size_t p, std::span<const Param> params, bool count, double& out) const {
        if (!has_param(params, "Parameter_Type")) return false;
        return cached(count ? token_spec(TokenScope::Target, "STRUCTURECOUNT") : token_spec(TokenScope::Target, "HASSTRUCTURE"), true,
                      static_cast<int32_t>(p), params, [&](double& v) {
            const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");  // on a miss only
            double only_complete = 0.0;
            param_number(params, "Parameter_Only_Consider_Complete", only_complete);
            const gal::PlanetState& ps = planets[p];
            int32_t n = 0;
            for (const ObjectHandle s : ps.structures) n += st.alive(s) && type_named(st.type(s), names) ? 1 : 0;
            if (ps.starbase && st.alive(ps.starbase) && type_named(st.type(ps.starbase), names)) ++n;
            if (only_complete != 1.0)
                for (const auto& q : ps.queue)
                    for (size_t i = 0; i < q.size(); ++i)
                        if ((count || i == 0) && type_named(q[i].type, names)) ++n;
            v = count ? static_cast<double>(n) : b2d(n > 0);
            return true;
        }, out);
    }
    bool has_base_of_level(size_t p, bool ground, std::span<const Param> params, double& out) const {
        double level = 1.0;
        param_number(params, "Parameter_Level", level);
        const auto l = static_cast<int32_t>(level + 0.5);
        if (l <= 0) return false;
        const int32_t have = ground ? sim.ground_base_level(static_cast<PlanetIndex>(p)) : planets[p].starbase_level;
        out = b2d(have >= l);
        return true;
    }
    bool is_faction(int32_t owner, std::span<const Param> params, double& out) const {
        if (!has_param(params, "Parameter_Faction")) return false;
        const uint32_t f = valid_player(owner) ? players[static_cast<size_t>(owner)].faction : gal::kNoIndex;
        bool is = false;
        for (const std::string_view n : param_texts(params, "Parameter_Faction"))
            is = is || (f < rules.factions.size() && ai_iequal(rules.factions[f].name, n));
        out = b2d(is);
        return true;
    }
    // Island analysis 0x4e4850 for Self [port: hop-count shortest paths]: components of Self's planets over the
    // routes, sizes, and the flags of the planets on the paths between islands.
    struct Islands {
        std::vector<int32_t> sizes;  // per island
        std::vector<uint8_t> connects, largest;
    };
    Islands islands(int32_t self) const {
        Islands is;
        const size_t n = planets.size();
        is.connects.assign(n, 0);
        is.largest.assign(n, 0);
        std::vector<int32_t> comp(n, -1);
        const gal::PlanetGraph& g = sim.graph();
        for (size_t i = 0; i < n; ++i) {
            if (comp[i] >= 0 || !planets[i].is_planet || planets[i].owner != self || !g.included(static_cast<PlanetIndex>(i))) continue;
            const auto c = static_cast<int32_t>(is.sizes.size());
            is.sizes.push_back(0);
            std::vector<PlanetIndex> stack{static_cast<PlanetIndex>(i)};
            comp[i] = c;
            while (!stack.empty()) {
                const PlanetIndex x = stack.back();
                stack.pop_back();
                ++is.sizes.back();
                for (uint32_t e = g.edge_begin(x); e < g.edge_end(x); ++e) {
                    const PlanetIndex y = g.neighbour(e);
                    if (y < n && comp[y] < 0 && planets[y].is_planet && planets[y].owner == self) {
                        comp[y] = c;
                        stack.push_back(y);
                    }
                }
            }
        }
        if (is.sizes.size() < 2) return is;
        // BFS from every planet of island a; the shortest path to the nearest planet of each other island.
        auto mark_path = [&](int32_t a, int32_t b, std::vector<uint8_t>& flags) {
            std::vector<int32_t> prev(n, -2);
            std::vector<PlanetIndex> q;
            for (size_t i = 0; i < n; ++i)
                if (comp[i] == a) {
                    prev[i] = -1;
                    q.push_back(static_cast<PlanetIndex>(i));
                }
            for (size_t h = 0; h < q.size(); ++h) {
                const PlanetIndex x = q[h];
                if (comp[x] == b) {
                    for (int32_t y = prev[x]; y >= 0 && comp[static_cast<size_t>(y)] != a; y = prev[static_cast<size_t>(y)])
                        flags[static_cast<size_t>(y)] = 1;
                    return;
                }
                for (uint32_t e = g.edge_begin(x); e < g.edge_end(x); ++e) {
                    const PlanetIndex y = g.neighbour(e);
                    if (y < n && prev[y] == -2 && planets[y].is_planet) {
                        prev[y] = static_cast<int32_t>(x);
                        q.push_back(y);
                    }
                }
            }
        };
        for (int32_t a = 0; a < static_cast<int32_t>(is.sizes.size()); ++a)
            for (int32_t b = 0; b < static_cast<int32_t>(is.sizes.size()); ++b)
                if (a != b) mark_path(a, b, is.connects);
        int32_t l1 = 0, l2 = -1;
        for (int32_t c = 1; c < static_cast<int32_t>(is.sizes.size()); ++c)
            if (is.sizes[static_cast<size_t>(c)] > is.sizes[static_cast<size_t>(l1)]) l1 = c;
        for (int32_t c = 0; c < static_cast<int32_t>(is.sizes.size()); ++c)
            if (c != l1 && (l2 < 0 || is.sizes[static_cast<size_t>(c)] > is.sizes[static_cast<size_t>(l2)])) l2 = c;
        if (l2 >= 0) mark_path(l1, l2, is.largest);
        return is;
    }

    // P4 ai: BlackMarketAbilitiesAvailable 0x65c280 / BlackMarketMinimumAbilityPrice 0x65e5e0 (AI_GALACTIC_TOKENS rows,
    // P4_SIM_SYSTEMS §1.7) [H unless marked]. Items = the black-market table (file order) offered on the planet: item
    // faction unset or the planet owner's faction ([inferred] the offer rule of P4 §1.3); "used" = purchased by the
    // Parameter_Faction player (the first player of that faction, index order [inferred]; none = nothing purchased).
    // Available: the planet carries Corruption_Black_Market (6) and some item is not purchased. Minimum price: min over
    // those items of Base_Cost x (Uncommon_Price_Multiplier when the item's faction lags its tech: P4 §1.3 single-player
    // rule) + Planet_Black_Market_Modifier; none -> 1e18 + modifier. [port] The tutorial costs are not used here.
    bool black_market(size_t p, std::span<const Param> params, bool available, double& v) const {
        uint32_t fac = gal::kNoIndex;
        for (const std::string_view n : param_texts(params, "Parameter_Faction")) {
            fac = rules.find_faction(n);
            if (fac != gal::kNoIndex) break;
        }
        if (fac == gal::kNoIndex) return false;  // faction parameter absent / unknown [H]
        int32_t buyer = -1;
        for (size_t i = 0; i < players.size() && buyer < 0; ++i)
            if (players[i].faction == fac) buyer = static_cast<int32_t>(i);
        const gal::PlanetState& ps = planets[p];
        const gal::SpecialRules& sp = rules.special;
        const uint32_t owner_fac = valid_player(ps.owner) ? players[static_cast<size_t>(ps.owner)].faction : gal::kNoIndex;
        const double modifier = static_cast<double>(sp.type(ps.type).black_market_modifier);
        constexpr int8_t kCorruptionBlackMarket = 6;  // Corruption_Black_Market
        bool any = false;
        double best = kNever;
        for (uint32_t i = 0; i < sp.items.size(); ++i) {
            const gal::BlackMarketItemDef& it = sp.items[i];
            if (it.faction != gal::kNoIndex && it.faction != owner_fac) continue;
            if (buyer >= 0 && sim.bm_has_item(buyer, i)) continue;
            any = true;
            float u = 1.0f;
            if (it.faction != gal::kNoIndex)
                for (size_t q = 0; q < players.size(); ++q)
                    if (players[q].faction == it.faction && sim.player_tech(static_cast<int32_t>(q)) < it.tech_level) {
                        u = it.uncommon_price_multiplier;
                        break;
                    }
            best = std::min(best, static_cast<double>(static_cast<float>(it.base_cost) * u));
        }
        if (available) {
            v = b2d(ps.corruption == kCorruptionBlackMarket && any);
            return true;
        }
        v = best + modifier;
        return true;
    }

    bool resolve_target(size_t p, std::string_view k, std::span<const Param> params, double& out) const {
        const gal::PlanetState& ps = planets[p];
        const auto ip = static_cast<int32_t>(p);
        if (k.substr(0, 11) == "ENEMYFORCE.") return resolve_force(p, true, k.substr(11), params, out);
        if (k.substr(0, 14) == "FRIENDLYFORCE.") return resolve_force(p, false, k.substr(14), params, out);
        if (k == "TARGETPOLITICALCONTROL") {
            const double v = static_cast<double>(static_cast<int32_t>(std::fabs(ps.control))) / gc_int(rules.constants.max_political_control);
            out = political_player(p) != ctx.self ? -v : v;
            return true;
        }
        if (k == "TARGETPLAYERID") {
            out = political_player(p);
            return true;
        }
        // IsBuilding, PlanetPerceptualEvaluator 0x65d740 [H] (#692): 1 when the planet's owner is Self and either of its
        // two production queues (ground, space) holds an entry (0x401960: queue i's count > 0), else 0. Not cached.
        if (k == "ISBUILDING") {
            out = b2d(ps.owner == ctx.self && valid_player(ctx.self) && (!ps.queue[0].empty() || !ps.queue[1].empty()));
            return true;
        }
        if (k == "ISHUMANCONTROLLED") {
            out = b2d(valid_player(ps.owner) && players[static_cast<size_t>(ps.owner)].human);
            return true;
        }
        const gal::EconomyConstants& gc = rules.constants;
        if (k == "STARBASELEVEL") return out = ps.starbase_level / gc_int(gc.max_starbase_level), true;
        if (k == "STARBASELEVELUNNORMALIZED") return out = ps.starbase_level, true;
        if (k == "GROUNDBASELEVEL") return out = sim.ground_base_level(static_cast<PlanetIndex>(p)) / gc_int(gc.max_groundbase_level), true;
        if (k == "GROUNDBASELEVELUNNORMALIZED") return out = sim.ground_base_level(static_cast<PlanetIndex>(p)), true;
        if (k == "MAXSTARBASELEVEL") return out = max_space_base(p) / gc_int(gc.max_starbase_level), true;
        if (k == "MAXSTARBASELEVELUNNORMALIZED") return out = max_space_base(p), true;
        // min(5, ...): a literal in retail too (0x372400 / 0x4b7eb0, MCX5_RE_ANSWERS Q1.2 [H]); the divisor is GC+0xF8.
        if (k == "MAXGROUNDBASELEVEL") return out = std::min(5, max_ground_base(p)) / gc_int(gc.max_groundbase_level), true;
        if (k == "MAXGROUNDBASELEVELUNNORMALIZED") return out = std::min(5, max_ground_base(p)), true;
        // Structure slots: D+0x230 ground slots (Special_Structures_Land), used 0x3f8af0 (galactic_slots.hpp, A2 f t01)
        // [port: no orbital (D+0x234) slots].
        const int32_t used_ground = galactic_ai_ground_slots_used(sim, static_cast<PlanetIndex>(p));
        if (k == "MAXSTRUCTURESLOTS") {  // 0x65e540: fails when GC+0xFC is 0 (MCX4_RE_ANSWERS_GALACTIC Q2.1)
            if (gc.max_special_structures == 0) return false;
            return out = max_ground_base(p) / gc_int(gc.max_special_structures), true;
        }
        if (k == "MAXSTRUCTURESLOTSUNNORMALIZED") return out = max_ground_base(p), true;
        if (k == "OPENSTRUCTURESLOTS")
            return cached(token_spec(TokenScope::Target, "OPENSTRUCTURESLOTS"), true, ip, params, [&](double& v) {
                const int32_t total = max_ground_base(p);
                v = total <= 0 ? 0.0 : 1.0 - static_cast<double>(used_ground) / static_cast<double>(total);
                return true;
            }, out);
        if (k == "OPENSTRUCTURESLOTSUNNORMALIZED") return out = max_ground_base(p) - used_ground, true;
        if (k == "OPENGROUNDCOMPANYSLOTS")
            return cached(token_spec(TokenScope::Target, "OPENGROUNDCOMPANYSLOTS"), true, ip, params, [&](double& v) {
                v = static_cast<double>(rules.constants.max_ground_forces_on_planet) - static_cast<double>(ps.surface.size());
                return true;
            }, out);
        if (k == "BASEINCOME" || k == "BASEINCOMENBTP")
            return cached_path(TokenScope::Target, k, true, ip, params, [&](double& v) {
                const int32_t group = political_player(p);
                double mx = 0.0;
                for (size_t i = 0; i < planets.size(); ++i)
                    if (planets[i].is_planet && (k == "BASEINCOME" || political_player(i) == group))
                        mx = std::max(mx, static_cast<double>(planets[i].base_value));
                v = mx <= 0.0 ? 0.0 : std::clamp(static_cast<double>(ps.base_value) / mx, 0.0, 1.0);
                return true;
            }, out);
        if (k == "INCOMEUNNORMALIZED")
            return cached(token_spec(TokenScope::Target, "INCOMEUNNORMALIZED"), true, ip, params, [&](double& v) {
                v = planet_income(p);
                return true;
            }, out);
        if (k == "TRADEROUTES")
            return cached(token_spec(TokenScope::Target, "TRADEROUTES"), true, ip, params, [&](double& v) {
                double mx = 0.0;
                for (const gal::PlanetState& q : planets)
                    if (q.is_planet) mx = std::max(mx, static_cast<double>(q.links.size()));
                v = ps.links.empty() || mx <= 0.0 ? 0.0 : static_cast<double>(ps.links.size()) / mx;
                return true;
            }, out);
        if (k == "ACTIVETRADEROUTES")
            return cached(token_spec(TokenScope::Target, "ACTIVETRADEROUTES"), true, ip, params, [&](double& v) {
                if (ps.links.empty()) {
                    v = 0.0;
                    return true;
                }
                int32_t friendly = 0;
                const GalaxyMap& m = sim.map();
                for (const uint32_t rt : ps.links) {
                    const PlanetIndex nb = m.routes.point_a[rt] == p ? m.routes.point_b[rt] : m.routes.point_a[rt];
                    const int32_t o = nb < planets.size() ? planets[nb].owner : -1;
                    if (valid_player(o) && valid_player(ps.owner) &&
                        (o == ps.owner || (!sim.is_hostile(o, ps.owner) && !neutral(o) && !neutral(ps.owner))))
                        ++friendly;
                }
                v = static_cast<double>(friendly) / static_cast<double>(ps.links.size());
                return true;
            }, out);
        if (k == "CONNECTSISOLATEDPLANETSBYFORCE" || k == "CONNECTSISOLATEDPLANETSBYLENGTH" || k == "CONNECTSLARGESTISLANDS") {
            const Islands is = islands(ctx.self);
            out = b2d(k == "CONNECTSLARGESTISLANDS" ? is.largest[p] != 0 : is.connects[p] != 0);
            return true;
        }
        // mcx4 t02 (MCX4_GAL2_RE_ANSWERS Q1 token table) [H]: leaves 0x65c160 / 0x65c120 (Self's value, 0 when none) and
        // 0x65c040 / 0x65bf70 (the largest value over every player not friendly to Self, neutrals too; players without a
        // value skipped; from 0). Cache life 15 s; no leaf fails. No shipped equation uses them (mods only).
        if (k == "FRIENDLYINTERNALCONNECTIVITY" || k == "FRIENDLYEXTERNALCONNECTIVITY" || k == "ENEMYINTERNALCONNECTIVITY" ||
            k == "ENEMYEXTERNALCONNECTIVITY")
            return cached_path(TokenScope::Target, k, true, ip, params, [&](double& v) {
                const bool internal = k.find("INTERNAL") != std::string_view::npos;
                v = 0.0;
                if (k[0] == 'F') {
                    v = std::max(0.0, connectivity(ctx.self, internal)[p]);
                    return true;
                }
                for (size_t q = 0; q < players.size(); ++q)
                    if (!friendly_to(ctx.self, static_cast<int32_t>(q)))
                        v = std::max(v, connectivity(static_cast<int32_t>(q), internal)[p]);
                return true;
            }, out);
        if (k == "ISCONNECTEDTO")
            return cached(token_spec(TokenScope::Target, "ISCONNECTEDTO"), true, ip, params, [&](double& v) {
                const std::vector<std::string_view> types = param_texts(params, "Parameter_Type");
                const bool fac = has_param(params, "Parameter_Faction");
                if (types.empty() && !fac) {
                    v = 0.0;
                    return true;
                }
                double a = 0.0;
                param_number(params, "Parameter_Attenuator", a);
                double best = 0.0;
                for (const uint32_t n : r.neighbours_[p]) {
                    bool match = planets[n].type < rules.types.size() && type_named(planets[n].type, types);
                    if (!match && fac) {
                        double f = 0.0;
                        if (!is_faction(planets[n].owner, params, f)) return false;
                        match = f > 0.0;
                    }
                    if (!match) continue;
                    if (a <= 0.0) {
                        v = 1.0;
                        return true;
                    }
                    // d = 0 only for a trade-route neighbour (0x3f7b30, docs/re/PLANET_TRADE_ROUTE_LIST.md) [H]: a
                    // free-hop neighbour keeps its distance
                    const double d = trade_linked(p, n) ? 0.0 : distance(p, n);
                    best = std::max(best, 1.0 - d / fleet_distance(sim) * a);
                }
                v = best;
                return true;
            }, out);
        if (k == "ISFACTION" || k == "OWNER.ISFACTION") return is_faction(ps.owner, params, out);
        if (k == "HASSTARBASEOFLEVEL") return has_base_of_level(p, false, params, out);
        if (k == "HASGROUNDBASEOFLEVEL") return has_base_of_level(p, true, params, out);
        if (k == "HASSTRUCTURE") return has_structure(p, params, false, out);
        if (k == "STRUCTURECOUNT") return has_structure(p, params, true, out);
        if (k == "HASCREDITSIPHON") return out = b2d(ps.siphon_player >= 0), true;
        if (k == "ISSURFACEACCESSIBLE") return out = b2d(sim.surface_accessible(static_cast<PlanetIndex>(p))), true;  // 0x375220 (destroyed -> 0)
        if (k == "ISCORRUPTED")
            return cached(token_spec(TokenScope::Target, "ISCORRUPTED"), true, ip, params, [&](double& v) {
                v = b2d(ps.corruption != gal::kCorruptionNone);  // false leaves the output unwritten (0) [H]
                return true;
            }, out);
        if (k == "ISCONNECTEDTOCORRUPTION")
            return cached(token_spec(TokenScope::Target, "ISCONNECTEDTOCORRUPTION"), true, ip, params, [&](double& v) {
                bool any = false;
                for (const uint32_t n : r.neighbours_[p]) any = any || planets[n].corruption != gal::kCorruptionNone;
                v = b2d(any);
                return true;
            }, out);
        if (k == "ISCORRUPTIONTRANSITIONACTIVE")
            return cached(token_spec(TokenScope::Target, "ISCORRUPTIONTRANSITIONACTIVE"), true, ip, params, [&](double& v) {
                v = b2d(sim.corruption_transition_active(static_cast<PlanetIndex>(p)));  // D+0x2E2 gaining || +0x2E3 removing
                return true;
            }, out);
        if (k == "TIMESINCECORRUPTIONCHANGE")  // 0x65f110, a2m t09 (A2M_T08_T10_T14_RE t08.3) [H]
            return out = galactic_ai_time_since_corruption_change(r.frame_, r.stamp_corruption_[p]), true;
        // P4 ai: type byte +0xBA = Planet_Retains_Residual_Influence, a bool that defaults true (OBJECT_TYPES §4.6 [H]).
        if (k == "RETAINSRESIDUALINFLUENCE")
            return out = b2d(ps.type >= r.types_.size() || r.types_[ps.type].retains_residual_influence), true;
        if (k == "TIMESINCESPACECONFLICT" || k == "TIMESINCEGROUNDCONFLICT" || k == "TIMESINCECONVERSION") {
            const int32_t s = k == "TIMESINCESPACECONFLICT" ? r.stamp_space_[p]
                              : k == "TIMESINCEGROUNDCONFLICT" ? r.stamp_ground_[p] : r.stamp_conversion_[p];
            out = galactic_ai_time_since_stamp(r.frame_, s);  // a2m t09 (t08.4) [H]: x spf, never = (double)1e18f
            return true;
        }
        if (k == "MARKUP") {
            out = r.hooks_.markup ? r.hooks_.markup(ctx.self, ip) : 0.0;
            return true;
        }
        // mcx8 t07 StoryTrigger on a planet (0x65eb10, lifetime 0; STORYB_T10_TRIGGER_AI §3.2) [H]: the player-root leaf with
        // the planet's game object as the flag's target, so only a TRIGGER_AI that named this planet (Param3) is seen.
        if (k == "STORYTRIGGER") {
            const std::vector<std::string_view> n = param_texts(params, "Parameter_Name");
            if (n.empty()) return false;
            const auto loc = static_cast<int32_t>(sim.store().id(ps.object));
            return out = b2d(r.hooks_.story_flag && r.hooks_.story_flag(ctx.self, n[0], loc)), true;
        }
        // mcx8 t07 HasIndigenousUnits (0x65c4e0, lifetime forever; AI_GALACTIC_TOKENS §1) [H]: over the planet type's
        // Potential_Indigenous_Power entries. No Parameter_Type: 1.0 if the type has any entry; else 1.0 if an entry's type
        // is one of the named types (an unknown name matches nothing). No owner, side or fog test; never fails on a planet.
        // [port] not cached: the value depends only on type data, so a cached and a fresh read agree.
        if (k == "HASINDIGENOUSUNITS") {
            const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
            const std::vector<SpawnMember>* list = ps.type < r.types_.size() ? &r.types_[ps.type].indigenous_power : nullptr;
            const bool hit = list != nullptr &&
                             (names.empty() ? !list->empty()
                                            : std::any_of(list->begin(), list->end(),
                                                          [&](const SpawnMember& m) { return type_named(m.type, names); }));
            return out = b2d(hit), true;
        }
        if (k.substr(0, 6) == "HINTS.") {
            for (const std::string_view h : kGalacticHints)
                if (k.substr(6) == h) {
                    // #244 (0x6dee80): the AI player's campaign markup value for this planet, else the hint-set default;
                    // a faction without a markup file has no Hints leaf (0x65f7b0) [M]
                    out = 0.0;
                    return !r.hooks_.hint || r.hooks_.hint(ctx.self, ip, h, out) ? true : no_path();
                }
            return no_path();
        }
        if (k == "TYPE.TOKEN") return out = static_cast<double>(ps.type), true;  // [L] the type evaluator's token
        // the planet's type evaluator is the global per-type evaluator the tactical side uses (A1_READINGS §23):
        // IsType = 1.0 when the planet's OWN type name is listed in Parameter_Type (case-insensitive), else 0.0; a planet
        // without a type fails. [M: the galactic wiring; the leaf is the shared one.] Stock galactic equations never use it;
        // Thrawn's Revenge picks planets by name with it (BasicGalacticEquations_Generated.xml, ...).
        if (k == "TYPE.ISTYPE") {
            if (ps.type >= rules.types.size()) return false;
            // param_texts' names without its vector (Thrawn's Revenge evaluates this leaf millions of times)
            const std::string_view own = rules.types[ps.type].name;
            bool named = false;
            for (const Param& q : params) {
                if (named || !ai_iequal(q.name, "Parameter_Type")) continue;
                if (q.value.kind == ParamValue::Kind::Enum) {
                    for (const std::string& e : q.value.enum_values) named = named || ai_iequal(own, e);
                } else if (q.value.kind != ParamValue::Kind::Number) {
                    named = ai_iequal(own, q.value.text);
                }
            }
            return out = b2d(named), true;
        }
        if (k == "BLACKMARKETABILITIESAVAILABLE" || k == "BLACKMARKETMINIMUMABILITYPRICE") {
            const bool avail = k == "BLACKMARKETABILITIESAVAILABLE";
            return cached_path(TokenScope::Target, k, true, ip, params,
                        [&](double& v) { return black_market(p, params, avail, v); }, out);
        }
        if (k == "BLACKMARKETPRICEMODIFIER")  // type float +0x800 (Planet_Black_Market_Modifier) [H]
            return cached(token_spec(TokenScope::Target, "BLACKMARKETPRICEMODIFIER"), true, ip, params, [&](double& v) {
                v = static_cast<double>(rules.special.type(ps.type).black_market_modifier);
                return true;
            }, out);
        // Target.Owner = the owner's galactic player evaluator (§8.2 "Roots"), for the player tokens TR uses through
        // it [M: the Owner sub-evaluator; other Owner.* player tokens stay unregistered here]. An unowned planet fails.
        if (k.substr(0, 6) == "OWNER.") {
            const std::string_view sub = k.substr(6);
            if (sub == "TIMESINCESPACEDEFENDER" || sub == "TIMESINCESPACEATTACKER" || sub == "TIMESINCEGROUNDDEFENDER" ||
                sub == "TIMESINCEGROUNDATTACKER" || sub == "BUDGETALLOCATION")
                return resolve_player(ps.owner, sub, params, out);
        }
        return no_path();  // IsContestable, HasBuiltObject, Force, TimeLastSeen*, ... are not registered
    }

    // ---------------- players ----------------
    std::vector<size_t> owned(int32_t pl) const {
        std::vector<size_t> o;
        for (size_t i = 0; i < planets.size(); ++i)
            if (planets[i].is_planet && political_player(i) == pl) o.push_back(i);
        return o;
    }
    // Player-object walk incl. units in transit (0x2acb70): fleet members, surface units, starbases, structures.
    template <class F>
    void player_objects(int32_t pl, F&& fn) const {
        for (const gal::FleetState& f : sim.fleets())
            if (f.alive && f.owner == pl)
                for (const ObjectHandle u : f.contents)
                    if (st.alive(u)) fn(u);
        for (const gal::PlanetState& ps : planets) {
            for (const ObjectHandle u : ps.surface)
                if (st.alive(u) && st.owner(u) == pl) fn(u);
            if (ps.starbase && st.alive(ps.starbase) && st.owner(ps.starbase) == pl) fn(ps.starbase);
            for (const ObjectHandle s : ps.structures)
                if (st.alive(s) && st.owner(s) == pl) fn(s);
        }
    }
    double player_total(int32_t pl, bool space, uint64_t cat) const {
        double s = 0.0;
        player_objects(pl, [&](ObjectHandle u) {
            const uint32_t t = st.type(u);
            if (t >= rules.types.size()) return;
            const gal::UnitKind kind = rules.types[t].kind;
            // A galactic starbase is a type pointer on the planet (PD +0x140), not a GOM object, so 0x66b1c0's object
            // walk never reaches it: neither its power nor its members count (A2GAL_READINGS §2.1; A2H_T02_SPACE_TOTAL:
            // retail HST 21135 / SST 24250 fit exactly without starbases) [H].
            if (kind == gal::UnitKind::StarBase) return;
            if (space) {
                // DUMMY_STARSHIP / DUMMY_SPACE_FIGHTER_SQUADRON: power by +0x1648. Any other type (A2I_TOKENS_RE §2.4, the
                // 0x66b1c0 correction) [H]: power when its byte +0x1E (Is_Special_Weapon_In_Space) is set or it is a
                // DUMMY_ORBITAL_STRUCTURE, and `cat` meets its structure mask +0x1658 (Capital when 0). With the default
                // all-bits category the mask always passes; companies and plain ground structures are out because they
                // are neither. Vanilla: those types have no AI_Combat_Power, so the branch adds 0.
                if (space_kind(kind)) {
                    if ((type_mask(t) & cat) != 0) s += power(t);
                } else if ((t < r.types_.size() && r.types_[t].special_weapon_space) || gal::is_orbital_structure_type(rules.types[t])) {
                    if ((cat & galactic_ai_structure_mask(r.types_, t, r.categories_)) != 0) s += power(t);
                }
            } else if (ground_kind(kind) && (type_mask(t) & cat) != 0) {
                s += power(t);  // DUMMY_GROUND_COMPANY only
            }
            // "+ per-tech members (0x373fd0 / 0x373ee0) matching +0x1648" for every walked object, in both variants
            // (AI_GALACTIC_TOKENS §3; exact list, A2F_RE_READS §2.3 [H]).
            s += galactic_ai_member_force(sim, r.types_, t, pl, cat, true);
        });
        return s;
    }
    // Owned planets where the Target leaf `fn` is > 0; failures propagate.
    template <class F>
    bool count_owned(int32_t pl, F&& fn, int32_t& n) const {
        n = 0;
        for (const size_t p : owned(pl)) {
            double v = 0.0;
            if (!fn(p, v)) return false;
            if (v > 0.0) ++n;
        }
        return true;
    }
    // MaintenanceUnnormalized 0x669420 (A2H_GALACTIC_AI_RE §3) [H]: 0 for a neutral faction; for Self, over the player's
    // fleets (orbiting and in transit), every member by its type (a company by its company type): k = type
    // Maintenance_Cost x faction Maintenance_Cost (float); when k != 0 and btime(T, no planet) != 0, + (cost / btime / 30) x k
    // (float terms, double sum). Surface units, starbases and structures add nothing. Another (non-neutral) root player
    // (A2I_TOKENS_RE §1.1) [H]: Σ over the target list of Target.EnemyForce.MaintenanceUnnormalized (the planet leaf,
    // no parameters), relative to Self, so the value does not depend on the root; fleets in transit add nothing. A planet
    // failure fails.
    bool maintenance_unnormalized(int32_t pl, bool self, double& out) const {
        out = 0.0;
        if (!valid_player(pl) || neutral(pl)) return true;
        if (!self) {
            for (size_t p = 0; p < planets.size(); ++p) {
                if (!planets[p].is_planet) continue;
                double x = 0.0;
                if (!force_maintenance_unn(p, true, {}, x)) return false;
                out += x;
            }
            return true;
        }
        const uint32_t f = players[static_cast<size_t>(pl)].faction;
        const float fm = f < rules.factions.size() ? rules.factions[f].maintenance_cost : 0.0f;
        double s = 0.0;
        for (const gal::FleetState& fl : sim.fleets()) {
            if (!fl.alive || fl.owner != pl) continue;
            for (const ObjectHandle u : fl.contents) {
                if (!st.alive(u)) continue;
                const uint32_t t = st.type(u);
                if (t >= rules.types.size()) continue;
                const gal::TypeInfo& ti = rules.types[t];
                const float k = ti.maintenance_cost * fm;
                if (k == 0.0f) continue;
                const float bt = gal::econ::build_time_t0(ti.build_time_seconds, rules.constants.production_speed_factor);
                if (bt == 0.0f) continue;
                s += static_cast<double>(static_cast<float>(ti.build_cost) / bt / static_cast<float>(kAiFps) * k);
            }
        }
        out = s;
        return true;
    }
    double gross_income(int32_t pl) const {
        double s = 0.0;
        for (const size_t p : owned(pl)) s += planet_income(p);
        return s;
    }
    uint32_t next_tech_type(int32_t pl) const {
        const int32_t tech = players[static_cast<size_t>(pl)].tech_level;
        for (size_t t = 0; t < rules.types.size(); ++t) {
            const gal::TypeInfo& ti = rules.types[t];
            if (ti.advances_tech == 0 || ti.tech_level != tech) continue;
            if (!ti.affiliation.empty() &&
                std::find(ti.affiliation.begin(), ti.affiliation.end(), players[static_cast<size_t>(pl)].faction) == ti.affiliation.end())
                continue;
            return static_cast<uint32_t>(t);
        }
        return gal::kNoIndex;
    }

    bool resolve_player(int32_t pl, std::string_view k, std::span<const Param> params, double& out) const {
        if (!valid_player(pl)) return false;  // unbound root (no human, no opponent) [H]
        const gal::PlayerState& ps = players[static_cast<size_t>(pl)];
        const bool self = pl == ctx.self;
        if (k == "PLANETSCONTROLLEDUNNORMALIZED" || k == "PLANETSCONTROLLED")
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                v = static_cast<double>(owned(pl).size());
                if (k == "PLANETSCONTROLLED") {
                    size_t n = 0;
                    for (const gal::PlanetState& q : planets) n += q.is_planet ? 1u : 0u;
                    v = n ? v / static_cast<double>(n) : 0.0;
                }
                return true;
            }, out);
        if (k == "SPACETOTALUNNORMALIZED" || k == "GROUNDTOTALUNNORMALIZED")
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                v = player_total(pl, k == "SPACETOTALUNNORMALIZED", category_param(params));
                return true;
            }, out);
        if (k == "SPACEDEFENDEDPLANETS" || k == "GROUNDDEFENDEDPLANETS")
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                const std::vector<size_t> o = owned(pl);
                if (o.empty()) {
                    v = 0.0;
                    return true;
                }
                double s = 0.0;
                for (const size_t p : o) {
                    double x = 0.0;
                    if (!has_force(p, !self, k == "SPACEDEFENDEDPLANETS", {}, x)) return false;
                    s += x;
                }
                v = s / static_cast<double>(o.size());
                return true;
            }, out);
        if (k == "MAXEDSTARBASES" || k == "MAXEDGROUNDBASES")
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                const std::vector<size_t> o = owned(pl);
                if (o.empty()) {
                    v = 0.0;
                    return true;
                }
                int32_t maxed = 0;
                for (const size_t p : o) {
                    const bool ground = k == "MAXEDGROUNDBASES";
                    const int32_t mx = ground ? std::min(5, max_ground_base(p)) : max_space_base(p);
                    const int32_t lv = ground ? sim.ground_base_level(static_cast<PlanetIndex>(p)) : planets[p].starbase_level;
                    if (mx == 0 || lv == mx) ++maxed;
                }
                v = static_cast<double>(maxed) / static_cast<double>(o.size());
                return true;
            }, out);
        if (k == "MAXSTARBASELEVEL" || k == "MAXSTARBASELEVELUNNORMALIZED" || k == "MAXGROUNDBASELEVEL" ||
            k == "MAXGROUNDBASELEVELUNNORMALIZED")
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                const bool ground = k.substr(0, 9) == "MAXGROUND";
                int32_t mx = 0;
                for (const size_t p : owned(pl))
                    mx = std::max(mx, ground ? sim.ground_base_level(static_cast<PlanetIndex>(p)) : planets[p].starbase_level);
                const int32_t gmax = ground ? rules.constants.max_groundbase_level : rules.constants.max_starbase_level;
                v = k.find("UNNORMALIZED") != std::string_view::npos ? mx : mx / gc_int(gmax);  // max of Target.<X>Level
                return true;
            }, out);
        if (k == "NUMSTARBASEOFLEVEL" || k == "NUMGROUNDBASEOFLEVEL" || k == "NUMSTRUCTURE" || k == "HASSTARBASEOFLEVEL" ||
            k == "HASGROUNDBASEOFLEVEL" || k == "HASSTRUCTURE")
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                int32_t n = 0;
                const bool structure = k == "NUMSTRUCTURE" || k == "HASSTRUCTURE";
                const bool ground = k.find("GROUND") != std::string_view::npos;
                const bool ok = count_owned(pl, [&](size_t p, double& x) {
                    return structure ? has_structure(p, params, false, x) : has_base_of_level(p, ground, params, x);
                }, n);
                if (!ok) return false;
                double count = 1.0;
                param_number(params, "Parameter_Count", count);
                const int32_t num = std::max(0, n - static_cast<int32_t>(count + 0.5) + 1);
                v = k.substr(0, 3) == "NUM" ? static_cast<double>(num) : b2d(num > 0);
                return true;
            }, out);
        if (k == "STRUCTURECOUNT")
            return cached(token_spec(TokenScope::Player, "STRUCTURECOUNT"), true, pl, params, [&](double& v) {
                v = 0.0;
                for (const size_t p : owned(pl)) {
                    double x = 0.0;
                    if (!has_structure(p, params, true, x)) return false;
                    v += x;
                }
                return true;
            }, out);
        if (k == "WORSTISLANDFRACTIONOFLARGEST") {
            if (!self) return out = 0.0, true;
            Islands is = islands(pl);
            if (is.sizes.size() < 2) return out = 0.0, true;
            std::sort(is.sizes.begin(), is.sizes.end(), std::greater<int32_t>());
            return out = static_cast<double>(is.sizes[1]) / static_cast<double>(is.sizes[0]), true;
        }
        // AverageGroundbase / AverageStarbase, GalacticPlayerPerceptualEvaluator 0x666df0 through the thunks 0x667100 /
        // 0x667110 (token GroundbaseLevel / StarbaseLevel) [H] (#692): the mean of that target token over the target-list
        // planets whose TargetPlayerID (truncated to int) is the root's id, summed in list order as doubles; 0 when the
        // player owns none; a planet whose evaluation fails fails the token. Lifetimes 5 / 9.
        if (k == "AVERAGEGROUNDBASE" || k == "AVERAGESTARBASE") {
            const std::string_view leaf = k == "AVERAGEGROUNDBASE" ? "GROUNDBASELEVEL" : "STARBASELEVEL";
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                v = 0.0;
                int32_t n = 0;
                for (size_t p = 0; p < planets.size(); ++p) {
                    if (!planets[p].is_planet) continue;
                    double id = 0.0, x = 0.0;
                    if (!resolve_target(p, "TARGETPLAYERID", {}, id)) return false;
                    if (static_cast<int32_t>(id) != pl) continue;
                    if (!resolve_target(p, leaf, {}, x)) return false;
                    v += x;
                    ++n;
                }
                if (v != 0.0) v /= static_cast<double>(n);
                return true;
            }, out);
        }
        if (k == "ANYCURRENTTHREATS")
            return cached(token_spec(TokenScope::Player, "ANYCURRENTTHREATS"), true, pl, params, [&](double& v) {
                v = 0.0;
                if (ps.human) return true;
                for (size_t p = 0; p < planets.size() && v == 0.0; ++p) {
                    const gal::PlanetState& q = planets[p];
                    if (!q.is_planet || !valid_player(q.owner) || !players[static_cast<size_t>(q.owner)].human) continue;
                    bool human_orbit = false;
                    for (const uint32_t f : q.orbit)
                        human_orbit = human_orbit || (f < sim.fleets().size() && sim.fleets()[f].alive &&
                                                      valid_player(sim.fleets()[f].owner) &&
                                                      players[static_cast<size_t>(sim.fleets()[f].owner)].human);
                    if (!human_orbit) continue;
                    for (const uint32_t n : r.neighbours_[p])
                        if (planets[n].owner == pl) v = 1.0;
                }
                return true;
            }, out);
        if (k == "AVERAGEAGEOFSPACEINTELLIGENCE" || k == "AVERAGEAGEOFGROUNDINTELLIGENCE") {
            if (!self) return false;  // Self only [H]
            return out = 0.0, true;   // fog off: TimeLastSeen = 0
        }
        if (k == "BUDGETFRACTIONTOBUILD")  // 0x667120 (A2H_GALACTIC_AI_RE §2) [H]
            return cached(token_spec(TokenScope::Player, "BUDGETFRACTIONTOBUILD"), true, pl, params, [&](double& v) {
                if (!self) {  // step 1: another root player -> 0
                    v = 0.0;
                    return true;
                }
                if (!r.hooks_.budget) return false;  // no goal system
                // Step 2: Parameter_Type (absent / unknown: fail); Parameter_Category default -1 = every category.
                const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
                const uint32_t t = names.empty() ? gal::kNoIndex : rules.find_type(names[0]);
                if (t == gal::kNoIndex) return false;
                const std::vector<std::string_view> cats = param_texts(params, "Parameter_Category");
                float rate = 0.0f, pool = 0.0f;
                if (!r.hooks_.budget(pl, cats.empty() ? std::string_view{} : cats[0], rate, pool)) return false;
                // Step 3: R = cost and T = btime without a planet (T0, GALACTIC_ECONOMY §2.3); queue q as the planet queues.
                const gal::TypeInfo& ti = rules.types[t];
                const float cost = static_cast<float>(ti.build_cost);
                float R = cost;
                float T = gal::econ::build_time_t0(ti.build_time_seconds, rules.constants.production_speed_factor);
                const uint32_t q = ti.build_cost >= 1 && sim.queue_kind(t) == gal::kGroundQueue ? 0u : 1u;
                bool inprog = false;
                // Step 4: the head entry of queue q of every target-list planet, in list order.
                for (size_t p = 0; p < planets.size(); ++p) {
                    if (!planets[p].is_planet) continue;
                    const std::vector<gal::BuildEntry>& queue = planets[p].queue[q];
                    if (queue.empty()) continue;
                    const gal::BuildEntry& e = queue.front();
                    if (e.type != t || e.player != pl) continue;
                    // p = clamp(1 - remaining (cached at the last advance) / T, 0, 1) [H]; [port] a 0 build time is done.
                    const float prog = e.build_time > 0.0f ? std::clamp(1.0f - e.remaining / e.build_time, 0.0f, 1.0f) : 1.0f;
                    const int64_t left = std::max<int64_t>(0, static_cast<int64_t>(e.start) + e.duration - sim.frame());
                    const float rem = static_cast<float>(left) / static_cast<float>(kAiFps);  // live timer (0x4ad310)
                    const QueueTask task = r.hooks_.queue_task ? r.hooks_.queue_task(pl, static_cast<int32_t>(p), q) : QueueTask{};
                    if (task.kind == QueueTask::Kind::None || task.kind == QueueTask::Kind::EndedReclaimed) {
                        v = 0.0;  // the whole token returns 0 at once [H]
                        return true;
                    }
                    if (task.kind == QueueTask::Kind::Ended) continue;
                    R = std::min(R, (1.0f - prog) * cost);
                    R = std::min(R, task.alloc);                    // 0x6928c0 (0 without a budget)
                    R = R - std::min(task.alloc, task.a + task.c);  // 0x692ca0: the goal's "have"
                    T = std::min(T, rem);
                    T = std::min(T, std::max(task.h, 0.0f));        // 0x692840 (0 without a budget)
                    inprog = true;
                }
                // Steps 5-6: D = (double)(T x rate) (+ pool when nothing is in progress); R / D, 1e18f for D <= 0.
                double D = static_cast<double>(T * rate);
                if (!inprog) D += static_cast<double>(pool);
                if (R < 0.0001f) v = 0.0;
                else if (D > 0.0) v = static_cast<double>(R) / D;
                else v = static_cast<double>(1.0e18f);
                return true;
            }, out);
        if (k == "CANADVANCETECH")
            return cached(token_spec(TokenScope::Player, "CANADVANCETECH"), true, pl, params, [&](double& v) {
                const uint32_t t = next_tech_type(pl);
                v = 0.0;
                if (t == gal::kNoIndex) return true;
                for (size_t p = 0; p < planets.size() && v == 0.0; ++p) {
                    if (!planets[p].is_planet) continue;
                    for (const auto& q : planets[p].queue)
                        for (size_t i = 0; i < q.size() && i < 2; ++i)
                            if (q[i].type == t && q[i].player == pl) v = 1.0;
                    if (galactic_ai_can_build(sim, pl, t, static_cast<PlanetIndex>(p))) v = 1.0;
                }
                return true;
            }, out);
        if (k == "HASTECHTOPRODUCE")
            return cached(token_spec(TokenScope::Player, "HASTECHTOPRODUCE"), true, pl, params, [&](double& v) {
                if (!has_param(params, "Parameter_Type")) return false;
                bool any = false;
                for (const std::string_view n : param_texts(params, "Parameter_Type")) {
                    const uint32_t t = rules.find_type(n);
                    if (t == gal::kNoIndex) continue;
                    const gal::TypeInfo& ti = rules.types[t];
                    const bool aff = ti.affiliation.empty() ||
                                     std::find(ti.affiliation.begin(), ti.affiliation.end(), ps.faction) != ti.affiliation.end();
                    any = any || (aff && ti.tech_level <= ps.tech_level);
                }
                v = b2d(any);
                return true;
            }, out);
        if (k == "GROSSINCOMEUNNORMALIZED" || k == "NETINCOMEUNNORMALIZED")
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                v = gross_income(pl);  // credits per income cycle (0x667fb0) [H]
                if (k == "NETINCOMEUNNORMALIZED") {  // 0x66a420: Gross - Unn (a non-Self root: A2I_TOKENS_RE §1.1) [H]
                    double m = 0.0;
                    if (!maintenance_unnormalized(pl, self, m)) return false;
                    v -= m;
                }
                return true;
            }, out);
        // 0x66a730(numerator, denominator) (A2I_TOKENS_RE §1.4) [H]: both paths on the root with no parameters; either
        // failing fails; den = 0: 0 when num = 0, else fail; otherwise num / den, no clamp (a negative net stays negative).
        if (k == "GROSSINCOMENBPTM" || k == "GROSSINCOMENBTF" || k == "NETINCOMENBPTM" || k == "NETINCOMENBTF")
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                double num = 0.0, den = 0.0;
                if (!resolve_player(pl, k.substr(0, 3) == "NET" ? "NETINCOMEUNNORMALIZED" : "GROSSINCOMEUNNORMALIZED", {}, num)) return false;
                const bool all = k.find("NBPTM") != std::string_view::npos;
                if (!resolve_player(pl, all ? "MAXALLPLANETSINCOMEUNNORMALIZED" : "MAXOWNEDPLANETSINCOMEUNNORMALIZED", {}, den)) return false;
                if (den == 0.0) {
                    if (num != 0.0) return false;
                    v = 0.0;
                    return true;
                }
                v = num / den;
                return true;
            }, out);
        // MaxAllPlanetsIncomeUnnormalized 0x6698f0 [H]: Σ potential income over every target-list planet (each float term
        // cast to double), lifetime -1 (computed once, kept for the game). MaxOwnedPlanetsIncomeUnnormalized 0x669ca0 [H]:
        // the same over the planets whose TargetPlayerID (truncated to int) is the root's id; lifetime 7.
        if (k == "MAXALLPLANETSINCOMEUNNORMALIZED" || k == "MAXOWNEDPLANETSINCOMEUNNORMALIZED") {
            const bool all = k == "MAXALLPLANETSINCOMEUNNORMALIZED";
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                v = 0.0;
                for (size_t p = 0; p < planets.size(); ++p) {
                    if (!planets[p].is_planet) continue;
                    if (!all) {
                        double id = 0.0;
                        if (!resolve_target(p, "TARGETPLAYERID", {}, id)) return false;
                        if (static_cast<int32_t>(id) != pl) continue;
                    }
                    v += potential_income(p);
                }
                return true;
            }, out);
        }
        if (k == "MAINTENANCE" || k == "MAINTENANCEUNNORMALIZED")  // 0x669110 / 0x669420 (A2H_GALACTIC_AI_RE §3) [H]
            return cached_path(TokenScope::Player, k, true, pl, params, [&](double& v) {
                if (!maintenance_unnormalized(pl, self, v)) return false;
                if (k == "MAINTENANCE") {  // Unn / GrossIncomeUnnormalized, 0 when the gross is 0
                    const double g = gross_income(pl);
                    v = g == 0.0 ? 0.0 : v / g;
                }
                return true;
            }, out);
        if (k == "TECHLEVEL") return out = ps.tech_level, true;
        if (k == "ISFACTION") return is_faction(pl, params, out);
        if (k == "ISDIFFICULTY") {
            if (!has_param(params, "Parameter_Difficulty_Level_Type")) return false;
            const int32_t d = ps.human || !r.hooks_.difficulty ? -1 : r.hooks_.difficulty(pl);
            if (d < 0) return out = 0.0, true;
            static constexpr std::string_view kNames[] = {"EASY", "NORMAL", "HARD"};
            bool is = false;
            for (const std::string_view n : param_texts(params, "Parameter_Difficulty_Level_Type"))
                is = is || (d < 3 && ai_iequal(kNames[d], n));
            return out = b2d(is), true;
        }
        if (k == "CREDITSUNNORMALIZED") {
            double c = 0.0;
            if (!ps.human && r.hooks_.ai_credits && r.hooks_.ai_credits(pl, c)) return out = c, true;
            return out = ps.account.credits, true;
        }
        if (k == "HASUNIT")
            return cached(token_spec(TokenScope::Player, "HASUNIT"), true, pl, params, [&](double& v) {
                if (!has_param(params, "Parameter_Type")) return false;
                const std::vector<std::string_view> names = param_texts(params, "Parameter_Type");
                double count = 1.0, complete = 0.0;
                param_number(params, "Parameter_Count", count);
                param_number(params, "Parameter_Only_Consider_Complete", complete);
                auto n = static_cast<int32_t>(count);
                // q2f t01 [H] (STRATEGIC_GAPS §1.7, A1_READINGS §29): the original's walk sees a company's transport (its
                // 0x3973b0 type = the company type) and each Company_Units member as its own object; the port keeps one
                // object per company, so its members are counted from the company type.
                player_objects(pl, [&](ObjectHandle u) {
                    const uint32_t t = st.type(u);
                    n -= type_named(t, names) ? 1 : 0;
                    if (t < rules.types.size())
                        for (const uint32_t m : rules.types[t].company_units) n -= type_named(m, names) ? 1 : 0;
                });
                if (!(complete > 0.0))
                    for (const gal::PlanetState& q : planets)
                        for (const auto& queue : q.queue)
                            for (const gal::BuildEntry& e : queue) n -= e.player == pl && type_named(e.type, names) ? 1 : 0;
                v = b2d(n <= 0);
                return true;
            }, out);
        if (k == "ACTIVEGOALS") {  // 0x6e0490 (A2H_GALACTIC_AI_RE §1) [H]
            // Exactly one Parameter_Category holding the category value: none, or a repeated parameter (a list value),
            // fails the token (0x5f4780 has no default) [H / M].
            const Param* cat = nullptr;
            int32_t n_cat = 0;
            for (const Param& p : params)
                if (ai_iequal(p.name, "Parameter_Category")) {
                    cat = &p;
                    ++n_cat;
                }
            if (n_cat != 1 || !r.hooks_.active_goals) return false;
            // One value: an AIGoalCategoryType literal carries exactly one name (A2I_TOKENS_RE §3.3).
            const std::vector<std::string_view> names = param_texts(std::span<const Param>(cat, 1), "Parameter_Category");
            if (names.size() != 1) return false;
            int32_t n = 0;
            if (!r.hooks_.active_goals(pl, names[0], n)) return false;
            return out = static_cast<double>(n), true;
        }
        if (k == "STORYTRIGGER") {
            const std::vector<std::string_view> n = param_texts(params, "Parameter_Name");
            if (n.empty()) return false;
            return out = b2d(r.hooks_.story_flag && r.hooks_.story_flag(pl, n[0], -1)), true;  // 0x6e08e0: target none
        }
        // q6 t03 (AI_GALACTIC_TOKENS §8.2) [H]: leaves 0x66b950 / 0x66b900 / 0x66b8b0 / 0x66b860, lifetime 0, no parameters,
        // no Self check, never fail: (NOW - stamp) / FPS seconds (int subtraction, NOW = the global logic frame), or the
        // float 1e18 widened to double when the player was never stamped.
        if (k == "TIMESINCESPACEDEFENDER" || k == "TIMESINCESPACEATTACKER" || k == "TIMESINCEGROUNDDEFENDER" ||
            k == "TIMESINCEGROUNDATTACKER") {
            const int which = k == "TIMESINCESPACEDEFENDER" ? 0 : k == "TIMESINCESPACEATTACKER" ? 1 : k == "TIMESINCEGROUNDDEFENDER" ? 2 : 3;
            const int32_t s = r.player_stamp(which, pl);
            out = s < 0 ? static_cast<double>(1.0e18f) : static_cast<double>(r.logic_frame_ - s) / static_cast<double>(kAiFps);
            return true;
        }
        // q6 t03 BudgetAllocation 0x6e0560 (§8.3) [H]: Self only, else the leaf fails; lifetime 2 s; the weight of the
        // Parameter_Category key in Self's budget, 0.0 for a key it does not hold.
        if (k == "BUDGETALLOCATION") {
            if (!self) return false;
            return cached(token_spec(TokenScope::Player, "BUDGETALLOCATION"), true, pl, params, [&](double& v) {
                return r.hooks_.budget_weight && r.hooks_.budget_weight(pl, budget_key(params), v);
            }, out);
        }
        // galab t06 (GALAB_ABILITIES_RE §8) [H]: HomePlanet = a root lookup of the planet "Planet_<type name>" for the
        // player's home planet type (player +0x188: the campaign Home_Location of the player's faction, set at campaign
        // setup). The rest of the path is that planet's target token (Self.HomePlanet.Type.Token = its type token, as
        // Target.Type.Token). No home planet (no Home_Location for the faction): the root is unbound and the leaf fails.
        if (k.substr(0, 11) == "HOMEPLANET.") {
            const PlanetIndex h = sim.home_planet(pl);
            if (h >= planets.size() || !valid_planet(static_cast<int32_t>(h))) return false;
            return resolve_target(static_cast<size_t>(h), k.substr(11), params, out);
        }
        return no_path();  // other player tokens are not registered here
    }

    // ---------------- game ----------------
    bool resolve_game(std::string_view k, std::span<const Param> params, double& out) const {
        if (k == "AGE") return out = galactic_ai_game_age(static_cast<int32_t>(sim.frame())), true;  // 0x6e1f20, a2m t09 [H]
        if (k == "TIMELINE") {
            // #243: 0x6e2140 = the current mode's int +0x9C, the highest tech level (+0x84) over the whole player list
            // (A2I_T01_FRAME_ORDER §3.1; written by 0x490580 at the end of the common tick 0x3639d0, after the T5 GOM
            // service; T9 only reads it; the era of TEXT_CURRENT_TIME_ERA). [port] read live: a tech change later in the
            // same frame (AI, Lua, a story SET_TECH_LEVEL at T9) shows one frame early; tier 1 (HotM parity unmoved).
            int32_t era = 0;
            for (const gal::PlayerState& p : sim.players()) era = std::max(era, p.tech_level);
            return out = static_cast<double>(era), true;
        }
        if (k == "ISSETUPPHASE" || k == "ISLANDCONTROLGAME") return out = 0.0, true;
        if (k == "ISCAMPAIGNGAME") return out = 1.0, true;  // galactic mode
        if (k == "ISSTORYCAMPAIGN") return out = b2d(r.hooks_.story_campaign), true;
        // mcx8 t07 InterventionsEnabled (0x6e1fb0, registered by the base Game evaluator 0x6e2170, lifetime 0) [H]: the
        // global game-settings flags (0x140b154bc): flag 0x20 (advanced options changed) clear -> 1.0, else flag 0x10
        // (random events) ? 1.0 : 0.0. Never fails. The host folds the two flags into the hook.
        if (k == "INTERVENTIONSENABLED") return out = b2d(r.hooks_.interventions_enabled), true;
        if (k == "PLANETSCORRUPTED" || k == "PLANETSCORRUPTEDUNNORMALIZED")
            return cached_path(TokenScope::Game, k, true, -1, params, [&](double& v) {
                int32_t n = 0, total = 0;
                for (const gal::PlanetState& ps : planets) {
                    if (!ps.is_planet) continue;
                    ++total;
                    n += ps.corruption != gal::kCorruptionNone ? 1 : 0;
                }
                v = k == "PLANETSCORRUPTED" ? (total ? static_cast<double>(n) / total : 0.0) : static_cast<double>(n);
                return true;
            }, out);
        for (const bool enemy : {true, false}) {
            const std::string_view pre = enemy ? "ENEMYFORCE." : "FRIENDLYFORCE.";
            if (k.substr(0, pre.size()) != pre) continue;
            const std::string_view leaf_name = k.substr(pre.size());
            if (!valid_player(ctx.self)) return false;
            if (leaf_name == "SPACETOTALUNNORMALIZED") return game_force(enemy, true, false, out);
            if (leaf_name == "GROUNDTOTALUNNORMALIZED") return game_force(enemy, false, false, out);
            if (leaf_name == "PERTARGETMAXSPACEFORCE") return game_force(enemy, true, true, out);
            if (leaf_name == "PERTARGETMAXGROUNDFORCE") return game_force(enemy, false, true, out);
            return no_path();
        }
        return no_path();  // ForceVisibility is not registered on the galactic Game [H]
    }
};

// ---------------------------------------------------------------- leaf cache readers and the signal 0xE

bool GalacticSimTokenResolver::enemy_force(int32_t self, PlanetIndex planet, bool space, uint64_t mask, double& out) const {
    EvalContext c;
    c.self = self;
    c.target = static_cast<int32_t>(planet);
    const Impl x(*this, c);
    if (!x.valid_planet(c.target)) return false;
    // 0x5f2430 binds Parameter_Category only for a non-zero mask (§9.9 "Consequence"): mask 0 is the no-parameter entry an
    // equation or a Game.<side> sum shares.
    std::vector<Param> params;
    if (mask != 0) {
        Param p;
        p.name = "Parameter_Category";
        p.value.kind = ParamValue::Kind::Identifier;
        p.value.text = mask_text(mask);
        params.push_back(std::move(p));
    }
    return x.force_unn(planet, true, space, params, out);
}

size_t GalacticSimTokenResolver::cache_size() const {
    std::lock_guard<std::shared_mutex> lock(mu_);
    return cache_.size();
}

uint32_t GalacticSimTokenResolver::visible_flags(PlanetIndex planet, int32_t player) const {
    if (player < 0 || static_cast<size_t>(player) >= visible_.size()) return 0;
    const std::vector<uint32_t>& v = visible_[static_cast<size_t>(player)];
    return planet < v.size() ? v[planet] : 0u;
}

void GalacticSimTokenResolver::raise_presence(PlanetIndex planet, int32_t player) {
    // The presence fold 0x3fd080 (GRC 2.3-2.4) signals the player's presence level: -1 when it owns the planet, else its
    // faction default | 0x71 (own fleet in orbit) | 0x191 (own surface unit). Only players with an AI system.
    const auto players = sim_->players();
    if (player < 0 || static_cast<size_t>(player) >= players.size() || !players[static_cast<size_t>(player)].ai) return;
    visibility_event(planet, player, sim_->visibility_sources(planet, player).presence);
}

void GalacticSimTokenResolver::visibility_event(PlanetIndex planet, int32_t player, uint32_t mask) {
    ++epoch_;  // CachedProbe: entries may change here
    const auto planets = sim_->planets();
    const auto players = sim_->players();
    if (planet >= planets.size() || !planets[planet].is_planet || player < 0 || static_cast<size_t>(player) >= players.size()) return;
    if (visible_.size() < players.size()) visible_.resize(players.size());
    std::vector<uint32_t>& row = visible_[static_cast<size_t>(player)];
    if (row.size() < planets.size()) row.resize(planets.size(), 0u);
    // Listener 0x661a50 / 0x6dde60 per node (M is one bit): covered -> recompute, visible := 1; else visible -> recompute,
    // visible := 0. So the recomputed masks are (mask | visible) and the new flags are the covered ones.
    const uint32_t recompute = (mask | row[planet]) & kFoggedBits;
    row[planet] = mask & kFoggedBits;
    if (recompute == 0) return;
    // Recompute 0x65ac40 / 0x6d8f80: a fresh context, Self := the event's player (= the system's), Target := the planet
    // (Enemy := the opponent [port: no fogged leaf reads it, left unbound]).
    EvalContext c;
    c.self = player;
    c.target = static_cast<int32_t>(planet);
    Impl x(*this, c);
    const auto ip = static_cast<int32_t>(planet);
    auto node = [&](const std::string& key, const std::string& path) {
        std::vector<std::vector<Param>> entries;
        {
            std::lock_guard<std::shared_mutex> lock(mu_);
            CacheKey lo;
            lo.leaf = key;
            lo.inst = ip;
            lo.self = player;
            lo.rehash();
            for (auto it = cache_.lower_bound(lo); it != cache_.end() && it->first.leaf == key && it->first.inst == ip &&
                                                   it->first.self == player;
                 ++it)
                entries.push_back(it->second.params);
        }
        if (entries.empty() || entries.size() > kRecomputeMaxEntries) return;
        x.force_leaf = &key;
        x.force_inst = ip;
        for (const std::vector<Param>& params : entries) {
            double v = 0.0;
            (void)x.resolve_target(planet, path, params, v);  // a success stores value and stamp NOW; a failure keeps the entry
        }
        x.force_leaf = nullptr;
        x.force_inst = -1;
    };
    // the fogged rows of the token spec table, each evaluator's in fog_order.
    static const auto fogged = [] {
        std::array<std::vector<const TokenSpec*>, 2> o;  // [0] planet (Target rows), [1] force (Force rows)
        for (const TokenSpec& t : kTokenSpecs)
            if (t.fog != 0) o[t.scope == TokenScope::Force ? 1 : 0].push_back(&t);
        for (auto& v : o)  // fog_order is unique per group (token_specs_valid)
            std::stable_sort(v.begin(), v.end(), [](const TokenSpec* a, const TokenSpec* b) { return a->fog_order < b->fog_order; });
        return o;
    }();
    for (const TokenSpec* t : fogged[0])
        if ((t->fog & recompute) != 0) node(std::string(t->key), std::string(t->path));
    for (const bool enemy : {false, true})  // FriendlyForce (+0xA8) is created before EnemyForce (+0xB0) [M: listener order]
        for (const TokenSpec* t : fogged[1])
            if ((t->fog & recompute) != 0)
                node(std::string(t->key_for(enemy)), std::string(enemy ? "ENEMYFORCE." : "FRIENDLYFORCE.") + std::string(t->path));
}

bool GalacticSimTokenResolver::dispatches(const EvalContext& ctx, Root root, std::string_view path) const {
    bool unmatched = false;
    double out = 0.0;
    switch (root) {
        case Root::Self:
        case Root::Human:
        case Root::Enemy: {
            Impl x(*this, ctx);
            x.unmatched = &unmatched;
            const int32_t p = root == Root::Self ? ctx.self : root == Root::Human ? ctx.human : ctx.enemy;
            (void)x.resolve_player(p, path, {}, out);
            break;
        }
        case Root::Target:
        case Root::Location: {
            Impl x(*this, ctx);
            x.unmatched = &unmatched;
            if (!x.valid_planet(ctx.target)) return false;
            (void)x.resolve_target(static_cast<size_t>(ctx.target), path, {}, out);
            break;
        }
        case Root::Game: {
            Impl x(*this, ctx);
            x.unmatched = &unmatched;
            (void)x.resolve_game(path, {}, out);
            break;
        }
    }
    return !unmatched;
}

namespace {
// The parser's key, or the path's names upper-cased and joined (resolve_token's rule).
std::string key_of(const TokenRef& token) {
    if (!token.key.empty() || !token.tokens) return std::string(token.key);
    std::string built;
    for (const TokenId id : token.path) {
        if (!built.empty()) built += '.';
        built += ai_upper_copy(token.tokens->name(id));
    }
    return built;
}
// The uncached tokens a CachedProbe still counts as reusable: they read only the map (planet type, hints, slot and
// starbase limits), each planet's owner, starbase level and surface, the players' factions, and the conflict / conversion
// stamps with the logic frame (both set by refresh, which moves the epoch). A caller reusing a value checks the
// planets' owners, starbase levels and surfaces and the players' factions itself (GalacticAiWorld's find_target memo).
bool frame_stable_token(Root root, std::string_view k) {
    if (root == Root::Self) return k == "ISFACTION";
    if (root != Root::Target && root != Root::Location) return false;
    return k == "ISFACTION" || k == "OWNER.ISFACTION" || k == "TYPE.ISTYPE" || k == "ISSURFACEACCESSIBLE" || k == "STARBASELEVEL" ||
           k == "STARBASELEVELUNNORMALIZED" || k == "MAXSTARBASELEVEL" || k == "MAXSTRUCTURESLOTSUNNORMALIZED" ||
           k.starts_with("HINTS.") || k == "TIMESINCECONVERSION" || k == "TIMESINCESPACECONFLICT" || k == "TIMESINCEGROUNDCONFLICT";
}
}  // namespace

bool GalacticSimTokenResolver::resolve(const EvalContext& ctx, const TokenRef& token, double& out) const {
    if (!t_probe) return resolve_token(ctx, token, out);
    bool cached = false;  // CachedProbe: did this token's value come from a cached leaf?
    bool* const outer = std::exchange(t_token_cached, &cached);
    const bool ok = resolve_token(ctx, token, out);
    t_token_cached = outer;
    if (cached) ++t_leaf_reads;
    else if (!frame_stable_token(token.root, key_of(token))) *t_probe = false;
    return ok;
}

bool GalacticSimTokenResolver::evaluate_function(const EvalContext& ctx, uint32_t ref, FunctionRun run, void* state,
                                                 double& out) const {
    if (!fmemo_.on || ref >= fmemo_.random_free.size() || !fmemo_.random_free[ref]) return run(state, out);
    const auto key = std::tuple{ref, ctx.self, ctx.target, ctx.enemy, ctx.human};
    uint64_t leaves = 0;
    bool found = false;
    {
        std::shared_lock<std::shared_mutex> lock(fmemo_.mu);
        if (const auto it = fmemo_.values.find(key); it != fmemo_.values.end()) {
            out = it->second.value;  // its tokens were all cached rows or frame-stable: the calling probe stays as it is
            leaves = it->second.leaves;
            found = true;
        }
    }
    if (found) {
        t_leaf_reads += leaves;
        if (!t_cache_uncounted) hits_.fetch_add(leaves, std::memory_order_relaxed);  // every one of those reads would hit now
        return true;
    }
    bool ok = false, keep = false;
    const uint64_t reads0 = t_leaf_reads;
    {
        const CachedProbe probe;  // an uncached token clears the caller's probe too
        ok = run(state, out);
        keep = ok && probe.all_cached();
    }
    if (keep) {
        std::lock_guard<std::shared_mutex> lock(fmemo_.mu);
        fmemo_.values.emplace(key, FunctionMemo::Kept{out, t_leaf_reads - reads0});
    }
    return ok;
}

bool GalacticSimTokenResolver::resolve_sum(const EvalContext& ctx, const TokenRun& run, double& out, size_t& failed) const {
    const ExprNode& first = run.x->nodes[run.x->sums[run.node->sum_begin]];
    if ((first.root != Root::Target && first.root != Root::Location) || first.path_key != "TYPE.ISTYPE" || !run.node->sum_cache)
        return TokenResolver::resolve_sum(ctx, run, out, failed);
    double v0 = 0.0;
    if (!resolve(ctx, run.term(0), v0)) {
        failed = 0;
        return false;
    }
    out = out + v0;
    // the planet the first term read (resolve_token: Location falls back to the target) and its type, in range there
    const int32_t at = first.root == Root::Location && ctx.location >= 0 ? ctx.location : ctx.target;
    const uint32_t type = sim_->planets()[static_cast<size_t>(at)].type;
    const auto& types = sim_->rules().types;
    constexpr uint32_t kUncounted = 0xFFFFFFFFu;
    uint32_t named = 0;
    {
        TokenSumCache& c = *run.node->sum_cache;
        std::lock_guard<std::mutex> lock(c.mu);
        if (c.owner != &types || c.owner_size != types.size()) {
            c.counts.assign(types.size(), kUncounted);
            c.owner = &types;
            c.owner_size = types.size();
        }
        if (c.counts[type] == kUncounted) {  // the first run on a planet of this type: how many of terms 1.. name it
            const std::string_view own = types[type].name;
            uint32_t n = 0;
            for (size_t i = 1; i < run.size(); ++i) {  // TYPE.ISTYPE's test, term by term
                bool hit = false;
                for (const Param& q : run.term(i).params) {
                    if (hit || !ai_iequal(q.name, "Parameter_Type")) continue;
                    if (q.value.kind == ParamValue::Kind::Enum) {
                        for (const std::string& e : q.value.enum_values) hit = hit || ai_iequal(own, e);
                    } else if (q.value.kind != ParamValue::Kind::Number) {
                        hit = ai_iequal(own, q.value.text);
                    }
                }
                n += hit ? 1u : 0u;
            }
            c.counts[type] = n;
        }
        named = c.counts[type];
    }
    // the other terms' values in any order give the same sum: 1.0 per naming term, and 0.0 changes only a -0.0
    for (uint32_t i = 0; i < named; ++i) out = out + 1.0;
    if (named + 1 < run.size()) out = out + 0.0;
    return true;
}

bool GalacticSimTokenResolver::resolve_token(const EvalContext& ctx, const TokenRef& token, double& out) const {
    if (!token.tokens) return false;
    std::string built;  // sp4a (S7): only for a token without the parser's key
    std::string_view key = token.key;
    if (key.empty()) {
        for (const TokenId id : token.path) {
            if (!built.empty()) built += '.';
            built += ai_upper_copy(token.tokens->name(id));
        }
        key = built;
    }
    if (key.empty()) return false;
    switch (token.root) {
        case Root::Self:
        case Root::Human:
        case Root::Enemy: {
            const int32_t p = token.root == Root::Self ? ctx.self : token.root == Root::Human ? ctx.human : ctx.enemy;
            const Impl x(*this, ctx);
            return x.resolve_player(p, key, token.params, out);
        }
        case Root::Target:
        case Root::Location: {
            EvalContext c = ctx;
            if (token.root == Root::Location) c.target = ctx.location >= 0 ? ctx.location : ctx.target;
            const Impl x(*this, c);
            if (!x.valid_planet(c.target)) return false;
            return x.resolve_target(static_cast<size_t>(c.target), key, token.params, out);
        }
        case Root::Game: {
            const Impl x(*this, ctx);
            return x.resolve_game(key, token.params, out);
        }
    }
    return false;
}

}  // namespace alamo::ai
