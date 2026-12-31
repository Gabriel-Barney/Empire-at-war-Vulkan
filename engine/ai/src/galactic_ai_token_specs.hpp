#pragma once

#include "alamo/ai/galactic_ai_tokens.hpp"

namespace alamo::ai::token_detail {

inline constexpr int32_t kLifeForever = -1;

// the token spec table - one row per root-relative, upper-case path a resolve_* handler evaluates (mcx0
// t05's path registry), with what its leaf cache and the fog recompute need. Read by the registry (path_registered,
// registered_paths, implements() and the load report's ai.token_coverage), by the handlers (every cached leaf takes its
// key and lifetime from its row: cached() with token_spec() for a literal path, a compile error when the path has no
// row, or spec_of() for a matched runtime path) and by the signal 0xE recompute (the rows with a fog mask), so a cache
// key or a fog mask is written once. GalacticSimTokenResolver::dispatches() runs the handlers themselves, and the registry
// test (test_token_registry) checks the two agree path by path in both directions; the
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
inline constexpr TokenSpec kTokenSpecs[] = {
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
    {TokenScope::Target, "DISTANCETONEARESTFRIENDLY", "T:DISTANCETONEARESTFRIENDLY", "", 15, 0x0, 0},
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
    {TokenScope::Game, "ACTIVESTORYGOALCOUNT", "", "", 0, 0x0, 0},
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
    {TokenScope::Game, "TIMESINCESTORYPOPUP", "", "", 0, 0x0, 0},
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
const TokenSpec* spec_of(TokenScope scope, std::string_view path);

// q6 t18 (§9.9): every fog mask M of a cached fogged leaf (single bits).
constexpr uint32_t fogged_bits() {
    uint32_t m = 0;
    for (const TokenSpec& t : kTokenSpecs) m |= t.fog;
    return m;
}
inline constexpr uint32_t kFoggedBits = fogged_bits();
static_assert(kFoggedBits == (0x200u | 0x80u | 0x20u | 0x10u | 0x8u));
// limit: retail AI_GALACTIC_TOKENS §9.9 (0x65ac40: +0xA8 < 0x65)
inline constexpr size_t kRecomputeMaxEntries = 100;                              // node +0xA8 < 0x65

}  // namespace alamo::ai::token_detail
