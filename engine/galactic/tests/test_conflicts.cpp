// alamo_galactic_conflict_tests: S10 battle transitions, galactic side (legacy docs/re/BATTLE_TRANSITIONS.md).
//   1. contrast table parsed from PGAICommands-style Lua text;
//   2. auto-resolve hand-computed cases (exchange of fire, winner, budgets, survival-roll RNG order,
//      degenerate space case, Super rule, transports, starbase downgrade);
//   3. the space force split (Â§2.3) hand-computed;
//   4. conflict flow on a synthetic galaxy: AI vs AI auto-resolve on fleet arrival, human Fight with a
//      tactical host (finish_battle write-back + retreat), human Pending choice (galaxy paused until
//      choose()), land invasion, determinism (two runs give the same conflict + galactic digests);
//   5. a2m r2: the auto-resolve bounty of Bounty_On_Faction abilities from corruption upgrades.
#include <alamo/test/galaxy_setup_builder.hpp>
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "alamo/galactic/auto_resolve.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/special_systems.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using namespace alamo::galactic;

using ::alamo::test::g_fail;

namespace {

constexpr uint64_t kCatFighter = 0x1, kCatCapital = 0x2, kCatInfantry = 0x4, kCatStructure = 0x8, kCatSuper = 0x10;

ContrastTable make_contrast() {
    ContrastTable t;
    ContrastRow f;
    f.enemy = "Fighter";
    f.enemy_mask = kCatFighter;
    f.friendly = {{"Fighter", kCatFighter, 1.0f}, {"Capital", kCatCapital, 0.5f}};
    ContrastRow c;
    c.enemy = "Capital";
    c.enemy_mask = kCatCapital;
    c.friendly = {{"Fighter", kCatFighter, 1.0f}, {"Capital", kCatCapital, 1.0f}};
    ContrastRow i;
    i.enemy = "Infantry";
    i.enemy_mask = kCatInfantry;
    i.friendly = {{"Infantry", kCatInfantry, 1.0f}, {"Structure", kCatStructure, 1.0f}};
    ContrastRow s;
    s.enemy = "Structure";
    s.enemy_mask = kCatStructure;
    s.friendly = {{"Infantry", kCatInfantry, 1.0f}};
    t.rows = {f, c, i, s};
    return t;
}

ArCombatant unit(int32_t owner, float p, uint64_t cats, const char* name = "Ship") {
    ArCombatant c;
    c.owner = owner;
    c.own_power = p;
    ArPiece piece;
    piece.name = name;
    piece.categories = cats;
    piece.power = p;
    c.pieces.push_back(piece);
    c.shot = piece;  // #193: one piece, its one shot
    return c;
}

// ---- 1. contrast parse ----------------------------------------------------------------------------------------
void test_contrast_parse() {
    const char* src =
        "function Foo()\n end\n"
        "function Set_Contrast_Values()\n"
        "\t_e_cnt = 1;\n"
        "\tEnemyContrastTypes[_e_cnt] = \"Fighter\"\n"
        "\tFriendlyContrastTypeNames = {\"AntiFighter\", \"Bomber\", \"Fighter\"}\n"
        "\tFriendlyContrastWeights =\t{4.0, 0.25, 1.0}\n"
        "\tFriendlyContrastTypes[_e_cnt] = WeightedTypeList.Create()\n"
        "\tFriendlyContrastTypes[_e_cnt].Parse(FriendlyContrastTypeNames, FriendlyContrastWeights)\n"
        "\t_e_cnt = _e_cnt+1;\n"
        "\tEnemyContrastTypes[_e_cnt] = \"Transport\" -- comment\n"
        "\tFriendlyContrastTypeNames = {\"Fighter\", \"Some_Unit\", }\n"
        "\tFriendlyContrastWeights =\t{1.0, 2.5}\n"
        "\tFriendlyContrastTypes[_e_cnt].Parse(FriendlyContrastTypeNames, FriendlyContrastWeights)\n"
        "end\n"
        "EnemyContrastTypes[9] = \"Ignored\"\n";
    auto mask = [](std::string_view n) -> uint64_t {
        if (n == "Fighter") return 1;
        if (n == "Bomber") return 2;
        if (n == "AntiFighter") return 4;
        if (n == "Transport") return 8;
        return 0;
    };
    ContrastTable t;
    std::vector<std::string> diag;
    CHECK(t.parse_lua(src, mask, &diag));
    CHECK(t.rows.size() == 2);
    if (t.rows.size() == 2) {
        CHECK(t.rows[0].enemy == "Fighter" && t.rows[0].enemy_mask == 1);
        CHECK(t.rows[0].friendly.size() == 3 && t.rows[0].friendly[0].weight == 4.0f && t.rows[0].friendly[1].weight == 0.25f);
        CHECK(t.rows[1].enemy == "Transport" && t.rows[1].friendly.size() == 2);
        CHECK(t.contrast(0, "X", 4) == 4.0f);       // AntiFighter category, first entry
        CHECK(t.contrast(0, "X", 2 | 1) == 0.25f);  // Bomber listed before Fighter
        CHECK(t.contrast(1, "some_unit", 0) == 2.5f);  // type-name entry, case-insensitive
        CHECK(t.contrast(1, "Other", 2) == 0.0f);
        // the AI weight 0x5f1f90 (mean of the matching weights != 1.0; 1.0 if only 1.0 entries match; 0 none).
        CHECK(t.ai_weight(0, "X", 4) == 4.0f);
        CHECK(t.ai_weight(0, "X", 2 | 1) == 0.25f);       // Bomber 0.25 + Fighter 1.0 match: mean of {0.25}
        CHECK(t.ai_weight(0, "X", 4 | 2 | 1) == 2.125f);  // mean of {4.0, 0.25}
        CHECK(t.ai_weight(0, "X", 1) == 1.0f);            // only the 1.0 entry matches
        CHECK(t.ai_weight(0, "X", 8) == 0.0f);
        CHECK(t.ai_weight(1, "some_unit", 1) == 2.5f);    // an exact type entry returns its weight at once
        CHECK(t.ai_weight(1, "Other", 2) == 0.0f && t.ai_weight(5, "X", 1) == 0.0f);
    }
    {  // Kedalbe (Capital | AntiFrigate) against the shipped Frigate row (A2K_T02_RE_ANSWERS Q2(b)): 3.0, not the first 1.0
        ContrastTable k;
        ContrastRow r;
        r.friendly = {{"AntiFrigate", 0x10, 3.0f}, {"Corvette", 0x20, 0.5f}, {"Fighter", 0x1, 1.0f}, {"Capital", 0x2, 1.0f}};
        k.rows = {r};
        CHECK(k.ai_weight(0, "Kedalbe_Battleship", 0x2 | 0x10) == 3.0f);
        CHECK(k.ai_weight(0, "Kedalbe_Battleship", 0x2) == 1.0f && k.contrast(0, "Kedalbe_Battleship", 0x2) == 1.0f);
    }
}

// ---- 2. auto-resolve ------------------------------------------------------------------------------------------
void test_auto_resolve_basic() {
    const ContrastTable ct = make_contrast();
    AutoResolveConstants k;
    AutoResolveInput in;
    in.space = true;
    in.attacker = 1;
    in.combatants = {unit(0, 1000.0f, kCatCapital), unit(1, 1000.0f, kCatCapital), unit(1, 1000.0f, kCatCapital)};
    in.players = {{0, true, true}, {1, true, true}};
    SimRng rng(4242u), copy(4242u);
    const AutoResolveResult r = auto_resolve(in, ct, k, rng);
    CHECK(r.valid && !r.degenerate);
    CHECK(r.side_player[0] == 0 && r.side_player[1] == 1);
    // Vectors [land, space, Fighter, Capital, Infantry, Structure].
    CHECK(r.vec[0][1] == 1000.0 && r.vec[0][3] == 1000.0 && r.vec[1][1] == 2000.0 && r.vec[1][3] == 2000.0);
    // Side 0 fires 1000 at R1 Capital 2000: c = 1, a = 1000, total 2000 - 1000.
    CHECK(r.rem[1][3] == 1000.0 && r.rem[1][1] == 1000.0);
    // Side 1: first shot a = 1000 (R0 Capital -> 0, total -> 0), second shot finds no target: total -= 1000.
    CHECK(r.rem[0][3] == 0.0 && r.rem[0][1] == -1000.0);
    CHECK(r.strength[0] == 0.0 && r.strength[1] == 2000.0);
    CHECK(r.winner == 1 && r.loser == 0);
    // Budgets: winner 1000 + 1000 x 0.25 = 1250; loser -1000 + 2000 x 0.2 = -600.
    CHECK(r.budget[1] == 1000.0 + 1000.0 * (1.0 - static_cast<double>(0.75f)));
    CHECK(r.budget[0] == -1000.0 + 2000.0 * (1.0 - static_cast<double>(0.80f)));
    // Side 0 (the loser, one pick: no draw), then side 1: one draw int(0, 1) picks the survivor (1250 - 333 > 0 -> pays
    // 1000, then 250 - 333 < 0).
    const int32_t first = copy.range_int(0, 1);
    CHECK(r.survives[0] == 0);
    CHECK(r.survives[static_cast<size_t>(1 + first)] == 1 && r.survives[static_cast<size_t>(2 - first)] == 0);
    CHECK(r.draws == 1 && rng.state() == copy.state());  // the loser's single pick needs no draw
    CHECK(r.retreating == -1 && r.losses[0] == 1 && r.losses[1] == 1);
    // Determinism: same input + seed -> same result digest.
    SimRng rng2(4242u);
    const AutoResolveResult r2 = auto_resolve(in, ct, k, rng2);
    StateHasher h1, h2;
    r.hash(h1);
    r2.hash(h2);
    CHECK(h1.digest() == h2.digest());
}

std::pair<uint8_t, float> sb(int bit, float factor) { return {static_cast<uint8_t>(bit), factor}; }

// the auto-resolve unit strength bonus (legacy docs/re/MCX4_T09_RE_ANSWERS.md Q9).
// ledger: verifies Ability_Base.Unit_Strength_Category
// ledger: verifies Ability_Base.Unit_Strength_Factor
// ArCombatant::strength_bonus holds the (Unit_Strength_Category bit, Unit_Strength_Factor) pairs of the type's abilities.
void test_auto_resolve_unit_strength() {
    const ContrastTable ct = make_contrast();
    AutoResolveConstants k;
    {  // table entry = max(factor - 1) per bit and side; the firing piece's own CategoryMask picks the entry.
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        ArCombatant cap = unit(0, 1000.0f, kCatCapital, "Cap");
        cap.strength_bonus = {sb(1, 1.2f), sb(1, 1.5f), sb(1, 0.5f)};  // bit 1 = Capital: entry 0.5 (factor <= 1 changes nothing)
        ArCombatant fig = unit(0, 100.0f, kCatFighter, "Fig");  // bit 0: entry 0, no bonus
        ArCombatant enemy = unit(1, 2000.0f, kCatCapital, "Enemy");
        enemy.strength_bonus = {sb(0, 3.0f)};  // the other side's pairs do not reach side 0's table
        in.combatants = {cap, fig, enemy};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng(7u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        // Cap: p' = 1.5 x 1000 = 1500 at Capital 2000 (c 1): a = 1500, p_left = (1 - 1500/1500) x 1000 = 0.
        // Fig: no bonus, 100 at the remaining 500 Capital. Totals: 2000 - 1500 - 100.
        CHECK(r.rem[1][3] == 400.0 && r.rem[1][1] == 400.0);
    }
    {  // running compare quirk: entries 0.5 (Fighter) and 1.2 (Infantry); b = 1.5 after bit 0, and 1.2 > 1.5 fails,
       // so the bonus is 1.5, not 2.2.
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        ArCombatant a = unit(0, 100.0f, kCatFighter | kCatInfantry, "Mixed");
        a.strength_bonus = {sb(0, 1.5f), sb(2, 2.2f)};
        in.combatants = {a, unit(1, 1000.0f, kCatFighter, "Enemy")};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng(7u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.rem[1][2] == 850.0 && r.rem[1][1] == 850.0);
    }
    {  // no target: the total drops by p' (bonus included). A Structure piece finds no category with R > 0.
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        ArCombatant a = unit(0, 100.0f, kCatStructure, "Pad");
        a.strength_bonus = {sb(3, 2.0f)};
        in.combatants = {a, unit(1, 1000.0f, kCatFighter, "Enemy")};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng(7u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.rem[1][2] == 1000.0 && r.rem[1][1] == 800.0);
    }
    std::printf("auto-resolve unit strength: per-side max(factor - 1), firer's own categories, running-compare quirk\n");
}

void test_auto_resolve_rules() {
    const ContrastTable ct = make_contrast();
    AutoResolveConstants k;
    {  // a2l t03 (A2L_T03_RE_ANSWERS Q6.3): the exchange of fire weighs with 0x5f1f90 (ai_weight), not the first match.
        // A Fighter | Capital piece against the Fighter row: Fighter 1.0 matches first, Capital 0.5 is the only weight
        // != 1.0 -> c = 0.5 (first match: 1.0). pc = 500 against R = 1000: a = 500 of the Fighter entry.
        AutoResolveInput in;
        in.space = true;
        in.attacker = 0;
        in.combatants = {unit(0, 1000.0f, kCatFighter | kCatCapital), unit(1, 1000.0f, kCatFighter)};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng(5u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(ct.ai_weight(0, "Ship", kCatFighter | kCatCapital) == 0.5f && ct.contrast(0, "Ship", kCatFighter | kCatCapital) == 1.0f);
        CHECK(r.valid && r.side_player[0] == 0 && r.vec[1][2] == 1000.0);
        CHECK(r.rem[1][2] == 500.0 && r.rem[1][1] == 500.0);
    }
    {  // degenerate space case: no power at all -> more combatants wins, the loser retreats, nothing dies
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        in.combatants = {unit(0, 0.0f, kCatCapital), unit(1, 0.0f, kCatCapital), unit(1, 0.0f, kCatCapital)};
        SimRng rng(1u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.degenerate && r.winner == 1 && r.loser == 0 && r.retreating == 0 && r.draws == 0);
        CHECK(r.survives[0] && r.survives[1] && r.survives[2]);
        in.combatants.pop_back();  // tie: the side that is not the attacker wins
        const AutoResolveResult t = auto_resolve(in, ct, k, rng);
        CHECK(t.winner == 0 && t.loser == 1);
    }
    {  // Super without an answer: the other side retreats and loses even when stronger
        AutoResolveInput in;
        in.space = true;
        in.attacker = 0;
        ArCombatant sup = unit(0, 100.0f, kCatSuper | kCatCapital);
        sup.super = true;
        in.combatants = {sup, unit(1, 5000.0f, kCatCapital)};
        SimRng rng(7u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.winner == 0 && r.loser == 1 && r.retreating == 1);
        in.combatants[1].super_killer = true;  // answered: strength decides
        const AutoResolveResult s = auto_resolve(in, ct, k, rng);
        CHECK(s.winner == 1 && s.retreating == -1);
    }
    {  // exact tie -> the attacker; both AI and one side not playable -> it loses outright
        AutoResolveInput in;
        in.space = false;
        in.attacker = 1;
        in.combatants = {unit(0, 100.0f, kCatInfantry, "Inf"), unit(1, 100.0f, kCatInfantry, "Inf")};
        SimRng rng(9u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.strength[0] == r.strength[1] && r.winner == 1);
        in.combatants = {unit(0, 100.0f, kCatInfantry, "Inf"), unit(1, 10.0f, kCatInfantry, "Inf")};
        const AutoResolveResult s = auto_resolve(in, ct, k, rng);
        CHECK(s.winner == 0);
        // Both sides keep positive strength (no contrast between them), both AI, side 0 not playable: it loses.
        in.combatants = {unit(0, 200.0f, 0, "Odd"), unit(1, 150.0f, kCatStructure, "Wall")};
        in.players = {{0, true, false}, {1, true, true}};
        const AutoResolveResult u = auto_resolve(in, ct, k, rng);
        CHECK(u.strength[0] == 50.0 && u.strength[1] == 150.0);
        CHECK(u.winner == 1 && u.budget[0] == 0.0 && !u.survives[0]);
    }
    {  // heroes are picked first; the winner keeps its weakest unit when nothing else survives
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        ArCombatant hero = unit(1, 300.0f, kCatCapital);
        hero.hero = true;
        in.combatants = {unit(0, 400.0f, kCatCapital), unit(1, 500.0f, kCatCapital), hero};
        SimRng rng(11u), copy(11u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        // Side 0 fires 400 at R1 Capital 800: a = 400, R1 = 400 / total 400. Side 1: 500 at 400 -> a = 400,
        // R0 Capital 0, total 400 - 400 - 0.2 x 500 = -100; hero 300: no target -> total -400.
        CHECK(r.rem[1][1] == 400.0 && r.rem[0][1] == -400.0);
        CHECK(r.winner == 1);
        // Winner budget 400 + 400 x 0.25 = 500: hero first (500 - 100 > 0 -> 200 left), then the other
        // (no draw: one left; 200 - 166.7 > 0 -> survives).
        CHECK(r.survives[2] == 1 && r.survives[1] == 1 && r.draws == 0 && rng.state() == copy.state());
        // Zero budget for the winner: it still keeps its weakest unit.
        AutoResolveConstants all;
        all.winner_attrition = 1.0f;
        in.combatants = {unit(0, 1000.0f, kCatCapital), unit(1, 900.0f, kCatFighter), unit(1, 800.0f, kCatFighter)};
        SimRng rng2(13u);
        const AutoResolveResult w = auto_resolve(in, ct, all, rng2);
        if (w.winner == 1) {
            CHECK(w.survives[2] == 1);  // weakest (800)
        }
    }
    {  // #2151: a carried company counts and fires in space; one whose transport stands in (no pieces) does neither
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        in.combatants = {unit(0, 500.0f, kCatCapital), unit(1, 500.0f, kCatCapital)};
        in.cargo = {{1, false, unit(1, 100.0f, kCatInfantry, "Inf"), true}, {1, false}};
        SimRng rng(17u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.vec[1][1] == 600.0 && r.vec[1][4] == 100.0 && r.vec[0][1] == 500.0);
        // The ships destroy each other. The company finds no infantry or structure to fire at: retail takes that shot from
        // the land total, so the space total stays. The company itself is left, in its row and in the total.
        CHECK(r.rem[0][1] == 0.0 && r.rem[1][1] == 100.0 && r.rem[1][4] == 100.0);
        CHECK(r.strength[1] == 200.0 && r.strength[0] == 0.0 && r.winner == 1);
        CHECK(r.cargo_survives[0] == 1 && r.cargo_survives[1] == 1);
        // A hero in a fighter of his own (Unique_Space_Unit) is no ground company: his lost shot costs the space total.
        in.cargo[0].ground_shot = false;
        const AutoResolveResult hero = auto_resolve(in, ct, k, rng);
        CHECK(hero.rem[0][1] == -100.0);
        in.cargo[0].ground_shot = true;
        // The company fires at a target it has a contrast against.
        in.combatants = {unit(0, 500.0f, kCatStructure, "Wall"), unit(1, 500.0f, kCatCapital)};
        const AutoResolveResult s = auto_resolve(in, ct, k, rng);
        CHECK(s.rem[0][5] == 400.0);
        // A winner that can afford no ship keeps its weakest, unless a transport is left to it (0x60a140). A battle
        // resolved from inside has no transports.
        for (const bool carries : {true, false})
            for (const bool from_tactical : {true, false}) {
                AutoResolveInput hard;
                hard.space = true;
                hard.from_tactical = from_tactical;
                hard.attacker = 1;
                hard.combatants = {unit(0, 100.0f, kCatCapital), unit(1, 500.0f, kCatCapital)};
                if (carries) hard.cargo = {{1, false}};
                AutoResolveConstants strict = k;
                strict.attrition_allowance = 10.0f;
                const AutoResolveResult h = auto_resolve(hard, ct, strict, rng);
                CHECK(h.winner == 1 && h.survives[1] == (carries && !from_tactical ? 0 : 1));
            }
    }
    {  // transports (space, loser cargo) and starbase downgrade
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        ArCombatant sb = unit(0, 600.0f, kCatStructure, "SB2");
        sb.starbase = {{12u, 600.0f}, {11u, 300.0f}};
        in.combatants = {unit(0, 100.0f, kCatCapital), unit(1, 3000.0f, kCatCapital), sb};
        in.cargo = {{0, false}, {0, true}, {0, false}, {0, false}};
        SimRng rng(21u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.winner == 1 && r.loser == 0);
        // k = 4 carried units: m = round(0.667 x 4) = 3 places, the hero's first (0x60aac0 [H], #2164).
        CHECK(r.cargo_survives == std::vector<uint8_t>({1, 1, 1, 0}));
        std::swap(in.cargo[1], in.cargo[3]);  // the hero last in the list
        CHECK(auto_resolve(in, ct, k, rng).cargo_survives == std::vector<uint8_t>({1, 1, 0, 1}));
        AutoResolveInput lone = in;  // a single transport has no place, whoever is in it; nor has a side that is not playable
        lone.cargo = {{0, true}};
        CHECK(auto_resolve(lone, ct, k, rng).cargo_survives == std::vector<uint8_t>({0}));
        lone.cargo = {{0, true}, {0, true}, {0, false}};
        lone.players = {{0, true, false}, {1, true, true}};
        CHECK(auto_resolve(lone, ct, k, rng).cargo_survives == std::vector<uint8_t>({0, 0, 0}));
        CHECK(r.retreating == 0);
        // Cargo triggered retreat, so the losing side uses retreat attrition.
        const double b = r.budget[0];
        CHECK(b == r.rem[0][1] + (r.vec[0][1] - r.rem[0][1]) * (1.0 - static_cast<double>(0.65f)));
        CHECK(!r.survives[2] && r.starbase_type[2] == kNoIndex);
        in.cargo.resize(1);  // k = 1 -> m = 0
        const AutoResolveResult one = auto_resolve(in, ct, k, rng);
        CHECK(one.cargo_survives[0] == 0);

        // Resolve the losing base first, with enough budget for the full level. Its hangar
        // must not consume the retreating ship's allowance.
        AutoResolveConstants generous = k;
        generous.loser_attrition = 0.0f;
        generous.tactical_multiplier = 0.25f;
        in.from_tactical = true;
        in.combatants[2].hero = true;
        in.combatants[2].spawned.push_back(unit(0, 400.0f, kCatFighter).shot);
        const AutoResolveResult lost = auto_resolve(in, ct, generous, rng);
        CHECK(lost.loser == 0 && lost.budget[0] == 275);  // 1100 / 4 covers the base at 1/3, not the 400 hangar
        CHECK(!lost.survives[2] && lost.starbase_type[2] == kNoIndex);
        CHECK(lost.survives[0]);

        in.from_tactical = false;
        // A winning base still falls to the highest level its side can afford.
        in.cargo.clear();
        sb.starbase.push_back({10u, 100.0f});  // the weakest-survivor fallback would choose this level
        in.combatants = {sb, unit(1, 50.0f, kCatCapital)};
        AutoResolveConstants limited = k;
        limited.attrition_allowance = 1.0f;
        const AutoResolveResult win = auto_resolve(in, ct, limited, rng);
        CHECK(win.winner == 0 && win.budget[0] >= 300 && win.budget[0] < 600);
        CHECK(win.survives[0] && win.starbase_type[0] == 11u);
        // One that can afford no level loses its base, though nothing else of it is left (#2164). Inside a battle the base
        // is the weakest unit, which stays.
        limited.attrition_allowance = 100.0f;
        for (const bool from_tactical : {false, true}) {
            in.from_tactical = from_tactical;
            const AutoResolveResult broke = auto_resolve(in, ct, limited, rng);
            CHECK(broke.winner == 0 && broke.survives[0] == (from_tactical ? 1 : 0));
            CHECK(broke.starbase_type[0] == (from_tactical ? 10u : kNoIndex));
        }
    }
}

// ---- 3. force split -----------------------------------------------------------------------------------------------
enum TypeId : uint32_t { tPlanetA, tPlanetB, tPlanetC, tSB1, tSB2, tFrigate, tFighters, tInfantry, tBarracks, tCorvette, tDeathStar, tUpgrade, tTypeCount };
enum Row : PlanetIndex { rA = 0, rB = 1, rC = 2 };
enum PlayerId : int32_t { pEmpire = 0, pUnder = 1, pNeutral = 2 };

GalacticRules make_rules() {
    GalacticRules r;
    FactionRules emp;
    emp.name = "Empire";
    emp.can_control_planets = emp.is_playable = true;
    FactionRules und;
    und.name = "Underworld";
    und.can_control_planets = und.is_playable = true;
    FactionRules neu;
    neu.name = "Neutral";
    neu.is_neutral = true;
    r.factions = {emp, und, neu};
    r.types.resize(tTypeCount);
    const char* pn[] = {"PlanetA", "PlanetB", "PlanetC"};
    for (uint32_t i = 0; i < 3; ++i) {
        r.types[i].name = pn[i];
        r.types[i].kind = UnitKind::Planet;
        r.types[i].credit_value = 10;
    }
    auto unit = [&r](uint32_t id, const char* name, UnitKind kind, float power) -> TypeInfo& {
        TypeInfo& t = r.types[id];
        t.name = name;
        t.kind = kind;
        t.ai_combat_power = power;
        t.build_cost = 100;
        t.build_time_seconds = 10;
        return t;
    };
    unit(tSB1, "SB_1", UnitKind::StarBase, 300.0f).base_level = 1;
    unit(tSB2, "SB_2", UnitKind::StarBase, 600.0f).base_level = 2;
    TypeInfo& fr = unit(tFrigate, "Frigate", UnitKind::SpaceUnit, 1000.0f);
    fr.hyperspace = true;
    fr.hyperspace_speed = 1.5f;
    unit(tFighters, "Fighters", UnitKind::Squadron, 0.0f);
    TypeInfo& inf = unit(tInfantry, "Infantry", UnitKind::GroundUnit, 100.0f);
    inf.hyperspace = true;
    inf.hyperspace_speed = 1.5f;
    unit(tBarracks, "Barracks", UnitKind::GroundStructure, 200.0f);
    TypeInfo& co = unit(tCorvette, "Corvette", UnitKind::SpaceUnit, 400.0f);
    co.hyperspace = true;
    co.hyperspace_speed = 2.0f;
    TypeInfo& ds = unit(tDeathStar, "Death_Star", UnitKind::SpaceUnit, 5000.0f);  // the galactic super weapon
    ds.hyperspace = true;
    ds.hyperspace_speed = 1.0f;
    ds.planet_destruction = true;
    return r;
}

ConflictRules make_conflict_rules() {
    ConflictRules c;
    c.contrast = make_contrast();
    c.super_category = kCatSuper;
    c.types.resize(tTypeCount);
    c.types[tSB1].categories = c.types[tSB2].categories = kCatStructure;
    c.types[tSB2].lower_starbase = tSB1;
    c.types[tFrigate].categories = kCatCapital;
    c.types[tFrigate].population = 2;
    c.types[tCorvette].categories = kCatCapital;
    c.types[tCorvette].population = 1;
    c.types[tFighters].members = {{tCorvette, 2}};  // a "squadron" container (members' power counts)
    c.types[tFighters].categories = kCatFighter;
    c.types[tInfantry].categories = kCatInfantry;
    c.types[tBarracks].categories = kCatStructure;
    c.types[tDeathStar].categories = kCatSuper;
    c.types[tDeathStar].population = 1;
    for (uint32_t p : {tPlanetA, tPlanetB, tPlanetC}) c.types[p].terrain = 0;  // Temperate
    ConflictFactionInfo f;
    f.space_unit_cap = 10.0f;
    c.factions = {f, f, f};
    return c;
}

GalacticSetup make_setup(std::vector<StartingForce> forces, bool empire_human, bool route_bc = true) {
    GalacticSetup s;
    alamo::test::GalaxySetupBuilder galaxy(s, "S10");
    const char* names[] = {"A", "B", "C"};
    const Vec3 pos[] = {{0, 0, 0}, {60, 0, 0}, {120, 0, 0}};
    for (uint32_t i = 0; i < 3; ++i) {
        galaxy.planet(names[i], pos[i]);
    }
    galaxy.route("A_B", rA, rB);
    if (route_bc) galaxy.route("B_C", rB, rC);
    else s.map.max_fleet_move_distance = 0.0f;  // no free (route-less) hop for the path finder either
    s.planet_type = {tPlanetA, tPlanetB, tPlanetC};
    PlayerSetup e;
    e.faction = 0;
    e.human = empire_human;
    e.ai = !empire_human;
    e.credits = 5000.0f;
    PlayerSetup u;
    u.faction = 1;
    u.ai = true;
    u.credits = 5000.0f;
    PlayerSetup n;
    n.faction = 2;
    s.players = {e, u, n};
    s.forces = std::move(forces);
    return s;
}

// #193 (docs/re/AUTORESOLVE_FIRE_AND_HANGARS.md): each combatant fires one shot (0x60d2a0); Starting_Spawned_Units at the
// owner's tech level enter the vector (0x60b0d0), and the first entry at the P of one member is the shot; the survival roll
// charges them before the test (0x60a140) [H]. A type with members fires their summed P [M].
void test_auto_resolve_one_shot() {
    std::printf("  #193: auto-resolve, one shot per combatant and hangar units\n");
    const GalacticRules gr = make_rules();
    ConflictRules cr = make_conflict_rules();
    cr.types[tSB2].spawned[0] = {{tFighters, 2}};  // Tech_0: 2 x Fighters (members 2 x Corvette 400: P 800 each)
    cr.types[tSB2].spawned[2] = {{tCorvette, 1}};  // Tech_2: 1 x Corvette
    const ArCombatant sb = make_ar_combatant(gr, cr, tSB2, pEmpire, true, 1);  // tech 1: Tech_0 (the next lower list)
    CHECK(sb.spawned.size() == 1 && sb.spawned[0].type == tFighters && sb.spawned[0].power == 1600.0f);
    CHECK(sb.shot.type == tFighters && sb.shot.power == 800.0f && sb.shot.categories == kCatCapital);
    const ArCombatant sb2 = make_ar_combatant(gr, cr, tSB2, pEmpire, true, 2);
    CHECK(sb2.spawned.size() == 1 && sb2.spawned[0].type == tCorvette && sb2.shot.type == tCorvette && sb2.shot.power == 400.0f);
    const ArCombatant above = make_ar_combatant(gr, cr, tSB2, pEmpire, true, 6);  // no list above Tech_5: its own shot
    CHECK(above.spawned.empty() && above.shot.type == tSB2 && above.shot.power == 600.0f && above.shot.categories == kCatStructure);
    const ArCombatant sq = make_ar_combatant(gr, cr, tFighters, pEmpire, true, 1);  // a squadron: its members' sum
    CHECK(sq.pieces.size() == 1 && sq.pieces[0].power == 800.0f && sq.shot.type == tFighters && sq.shot.power == 800.0f &&
          sq.shot.categories == kCatCapital);
    const ArCombatant sq_land = make_ar_combatant(gr, cr, tFighters, pEmpire, false, 1);  // land: counted once too
    CHECK(sq_land.pieces.size() == 1 && sq_land.pieces[0].power == 800.0f && sq_land.shot.power == 800.0f);
    std::printf("    starbase tech 1: hangar 2 x 800 in the vector, shot %.0f (one squadron); tech 2: shot %.0f; squadron shot %.0f\n",
                static_cast<double>(sb.shot.power), static_cast<double>(sb2.shot.power), static_cast<double>(sq.shot.power));

    const ContrastTable ct = make_contrast();
    const AutoResolveConstants k;
    {  // two 500 pieces in the vector, one 500 shot: the enemy's Capital loses 500, not 1000
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        ArCombatant two = unit(0, 500.0f, kCatCapital);
        two.pieces.push_back(two.pieces[0]);
        in.combatants = {two, unit(1, 2000.0f, kCatCapital)};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng(7u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.vec[0][3] == 1000.0 && r.rem[1][3] == 1500.0 && r.rem[1][1] == 1500.0);
        std::printf("    two pieces, one shot: enemy Capital 2000 -> %.0f\n", r.rem[1][3]);
    }
    {  // the winner's hangar is charged before its survival test: 1226 - 900 leaves 326 < 1000 x 0.333 (dies); without the
       // charge it would survive
        AutoResolveInput in;
        in.space = true;
        in.attacker = 1;
        ArCombatant carrier = unit(1, 1000.0f, kCatCapital);
        ArPiece hangar;
        hangar.name = "Hangar";
        hangar.categories = kCatCapital;
        hangar.power = 900.0f;
        carrier.spawned.push_back(hangar);
        in.combatants = {unit(0, 900.0f, kCatCapital), carrier, unit(1, 1.0f, kCatCapital)};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng(11u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.winner == 1 && r.vec[1][3] == 1901.0 && r.rem[1][1] == 1001.0);
        CHECK(r.budget[1] == 1001.0 + 900.0 * (1.0 - static_cast<double>(k.winner_attrition)));
        CHECK(r.survives[1] == 0 && r.survives[2] == 1 && r.losses[1] == 1);
        std::printf("    winner budget %.0f, hangar 900 charged first: the carrier dies, the 1-power unit survives\n", r.budget[1]);
    }
}

struct World {
    GalacticRules rules = make_rules();
    ConflictRules crules = make_conflict_rules();
    objects::GameObjectTypes types;
    objects::IdCounter ids;
    objects::ObjectStore store{objects::ModeKind::Galactic, objects::StoreKind::Primary, types, &ids};
    SimRng rng{0x5150u};
    GalacticSim sim{rules, store, rng};
    std::unique_ptr<ConflictManager> cm;
    World(std::vector<StartingForce> forces, bool empire_human, bool route_bc = true, bool story_campaign = false)
        : World(make_setup(std::move(forces), empire_human, route_bc), story_campaign) {}
    explicit World(GalacticSetup setup, bool story_campaign = false) {
        std::vector<std::string> diag;
        setup.story_campaign = story_campaign;
        CHECK(sim.start(setup, &diag));
        sim.set_emit_events(true);
        cm = std::make_unique<ConflictManager>(sim, crules, rng);
        cm->attach();
    }
    uint32_t fleet(PlanetIndex p, int32_t player) const {
        const std::vector<uint32_t> f = sim.fleets_at(p, player);
        return f.empty() ? kNoFleet : f[0];
    }
    // Moves the Underworld fleet at C to B and runs until it arrived (conflict queued + serviced).
    int arrive_at_b() {
        const uint32_t f = fleet(rC, pUnder);
        CHECK(f != kNoFleet);
        CHECK(sim.move_fleet(pUnder, f, rB) == commands::RejectReason::None);
        int n = 0;
        while (n < 2000 && sim.fleets()[f].alive && sim.fleets()[f].moving) {
            sim.update();
            ++n;
        }
        return n;
    }
    uint64_t digest() const {
        StateHasher h;
        sim.hash_state(h);
        cm->hash(h);
        return h.digest();
    }
};

// TR Bacta War, Kuat. The campaign supplies the same 23 ships in both games. At 300 cap,
// retail holds three Imperial IIs and one Imperial I, with all four carriers on the field.
void test_space_reserve_groups() {
    World w({{pEmpire, rA, tFrigate}}, false);
    w.crules.factions[pEmpire].space_unit_cap = 300.0f;
    const char* names[] = {"Carrack_Cruiser", "Lancer_Frigate", "Kendel_Luminous", "Imperial_II_Star_Destroyer",
                           "Imperial_I_Star_Destroyer", "Ton_Falk_Escort_Carrier", "Strike_Cruiser"};
    const int32_t costs[] = {6, 3, 65, 40, 33, 9, 7};
    const uint32_t orbit[] = {0, 1, 2, 3, 3, 3, 3, 3, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 6, 1, 1, 1, 1};
    std::vector<objects::ObjectHandle> units;
    for (uint32_t type : orbit) {
        w.rules.types[type].name = names[type];
        w.crules.types[type] = {};
        w.crules.types[type].population = costs[type];
        objects::SpawnParams sp;
        sp.owner = pEmpire;
        sp.type = type;
        units.push_back(w.store.create(sp));
    }
    BattleForces f;
    w.cm->split_space_forces(pEmpire, units, f);
    const std::vector<objects::ObjectHandle> held = {units[3], units[4], units[5], units[8]};
    CHECK(f.reserve == held);
    // Kuat's tactical creation order, indexed by the parent ship in orbit.
    // Each pass appends to the fleet, including the second destroyer and last carrier in C.
    const size_t deployed[] = {0, 2, 22, 7, 13, 9, 18, 21, 20, 19, 1, 12, 11, 17, 16, 15, 14, 6, 10};
    CHECK(f.start.size() == std::size(deployed));
    for (size_t i = 0; i < f.start.size() && i < std::size(deployed); ++i)
        CHECK(f.start[i] == units[deployed[i]]);

    // A repeated name must not lose the units belonging to a different type index.
    w.rules.types[4].name = w.rules.types[3].name;
    w.cm->split_space_forces(pEmpire, units, f);
    for (auto h : units) {
        CHECK(std::count(f.start.begin(), f.start.end(), h) + std::count(f.reserve.begin(), f.reserve.end(), h) == 1);
    }
}

void test_force_split() {
    World w({{pEmpire, rA, tFrigate}}, false);
    ConflictRules& c = w.crules;
    c.factions[0].space_unit_cap = 10.0f;
    // Units: container x2 (Fighters), Frigate (pop 2) x3, Corvette (pop 1) x4, interleaved.
    std::vector<objects::ObjectHandle> units;
    auto mk = [&w](uint32_t t) {
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = pEmpire;
        return w.store.create(sp);
    };
    const uint32_t order[] = {tFrigate, tFighters, tCorvette, tFrigate, tCorvette, tCorvette, tFighters, tFrigate, tCorvette};
    for (uint32_t t : order) units.push_back(mk(t));
    BattleForces f;
    w.cm->split_space_forces(pEmpire, units, f);
    // Containers: 2 slots (cap 8). Pass A: last Frigate (cap 6), last Corvette (cap 5). Pass B (n = 5):
    // Frigate floor(2/5 x 5 + 0.5) / 2 = 1, Corvette floor(3/5 x 5 + 0.5) / 1 = 3 -> used 5, cap 0.
    // Reserve: the first Frigate only.
    CHECK(f.start.size() == 8 && f.reserve.size() == 1);
    CHECK(!f.reserve.empty() && f.reserve[0] == units[0]);
    // Squadron holders keep their slots among the deployed units.
    CHECK(f.start.size() == 8 && f.start[0] == units[1] && f.start[5] == units[6]);
    // Smaller cap: 3 -> containers 2 (cap 1), pass A: Frigate (2) does not fit, Corvette fits (cap 0).
    c.factions[0].space_unit_cap = 3.0f;
    w.cm->split_space_forces(pEmpire, units, f);
    CHECK(f.start.size() == 3 && f.reserve.size() == 6);
    // trl2 t07 (BATTLE_TRANSITIONS §2.3 rule 1): a TACTICAL_SUPER_WEAPON unit always starts, without using the cap, in the
    // cap split and in the forced-type / flagship branch.
    c.types[tDeathStar].super_weapon = true;
    c.types[tDeathStar].population = 10;
    units.insert(units.begin(), mk(tDeathStar));
    w.cm->split_space_forces(pEmpire, units, f);
    CHECK(f.start.size() == 4 && f.reserve.size() == 6);
    CHECK(!f.start.empty() && f.start[0] == units[0]);
    c.factions[0].space_unit_cap = 0.0f;
    w.cm->split_space_forces(pEmpire, units, f);
    CHECK(f.start.size() == 1 && f.reserve.size() == 9);
    w.cm->split_space_forces(pEmpire, units, f, tCorvette, false, {});
    CHECK(f.reserve.size() == 8);
    CHECK(f.start.size() == 2 && f.start[0] == units[0] && f.start[1] == units[3]);

    // #2147 [H]: transports start first, up to the cap in a count of their own, and leave the ships' share alone.
    c.types[tInfantry].space_transport = tCorvette;
    c.factions[0].space_unit_cap = 2.0f;
    units = {mk(tCorvette), mk(tInfantry), mk(tCorvette), mk(tInfantry), mk(tInfantry), mk(tCorvette)};
    w.cm->split_space_forces(pEmpire, units, f);
    CHECK(f.start.size() == 4 && f.start[0] == units[1] && f.start[1] == units[3]);
    CHECK(f.reserve.size() == 2 && f.reserve[0] == units[4] && f.reserve[1] == units[0]);
    w.cm->split_space_forces(pEmpire, units, f, tFrigate, true, {units[2]});  // behind a lead they all wait
    CHECK(f.start.size() == 1 && f.start[0] == units[2] && f.reserve.size() == 5);
}

// ---- 4. conflict flow ---------------------------------------------------------------------------------------------
void test_ai_auto_resolve() {
    World w({{pEmpire, rB, tFrigate}, {pEmpire, rB, tSB1}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, false);
    w.arrive_at_b();
    const auto& log = w.cm->log();
    CHECK(log.size() == 1);
    if (log.size() == 1) {
        CHECK(log[0].how == 1 && log[0].attacker == pUnder && log[0].defender == pEmpire);
        CHECK(log[0].winner == pUnder || log[0].winner == pEmpire);
        std::printf("ai auto-resolve: %s\n", log[0].text(w.sim).c_str());
    }
    CHECK(w.cm->space_queue().empty() && w.cm->state() == ConflictState::Idle);
    CHECK(!w.sim.paused() && !w.sim.planets()[rB].in_battle);
    // Story events: BattleWon + BattleLost (+ BattleRetreat when someone retreated).
    int won = 0, lost = 0;
    for (const GalacticEvent& e : w.sim.events()) {
        won += e.kind == GalacticEventKind::BattleWon;
        lost += e.kind == GalacticEventKind::BattleLost;
    }
    CHECK(won == 1 && lost == 1);
    // The loser has no combat ship left in orbit of B (destroyed or retreating).
    const int32_t loser = log.empty() ? -1 : log[0].loser;
    for (uint32_t f : w.sim.fleets_at(rB, loser)) CHECK(w.sim.fleets()[f].moving || w.sim.fleets()[f].contents.empty());
    // Determinism.
    World w2({{pEmpire, rB, tFrigate}, {pEmpire, rB, tSB1}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, false);
    w2.arrive_at_b();
    CHECK(w.digest() == w2.digest());
}

// mcx4 t05 (legacy docs/re/MCX4_RE_ANSWERS_TACTICAL.md §13): a named hero killed by an auto-resolve or in a fought battle
// schedules its respawn (Default_Hero_Respawn_Time) at the conflict planet; Respawn_Whole_Team_When_Killed is read into
// the conflict type info for the tactical battle end.
void test_hero_respawn_after_battle() {
    std::printf("  mcx4 t05: hero respawn after battle deaths\n");
    {  // auto-resolve: four Empire frigates and a starbase crush the Underworld's lone hero corvette.
        World w({{pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate},
                 {pEmpire, rB, tSB1}, {pUnder, rC, tCorvette}},
                false);
        w.rules.special.types.resize(tTypeCount);
        w.rules.special.types[tCorvette].named_hero = true;
        w.rules.special.default_hero_respawn_time = 40.0f;
        const uint32_t fc = w.fleet(rC, pUnder);
        CHECK(fc != kNoFleet && w.sim.fleets()[fc].contents.size() == 1);
        const ObjectHandle hero = fc != kNoFleet ? w.sim.fleets()[fc].contents[0] : ObjectHandle{};
        const auto hero_id = static_cast<int32_t>(w.store.id(hero));
        w.sim.set_emit_events(true);
        const int32_t f0 = w.sim.frame();
        w.arrive_at_b();
        CHECK(w.cm->log().size() == 1 && w.cm->log()[0].winner == pEmpire);
        CHECK(!w.store.alive(hero));
        // MCX4_GAL2_RE_ANSWERS Q4: an auto-resolve kill takes Die's own respawn, not "hero defeated" 0x3a01f0, so its
        // ObjectDestroyed carries value 1 (the story raises no STORY_DEFEAT_HERO for it).
        int32_t kill_value = -1;
        for (const GalacticEvent& e : w.sim.events())
            if (e.kind == GalacticEventKind::ObjectDestroyed && e.object == hero_id) kill_value = e.value;
        CHECK(kill_value == 1);
        const auto pending = w.sim.respawns_pending(rB);
        CHECK(pending.size() == 1 && pending[0].type == tCorvette && pending[0].owner == pUnder);
        CHECK(pending.empty() || (pending[0].due > f0 + 30 * 40 - 60 && pending[0].due <= w.sim.frame() + 30 * 40));
    }
    {  // a fought battle's result: the hero in BattleResult::destroyed respawns at the conflict planet.
        World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}, {pUnder, rC, tFrigate}}, true);
        w.rules.special.types.resize(tTypeCount);
        w.rules.special.types[tCorvette].named_hero = true;
        w.cm->config().human_choice = BattleChoice::Fight;
        w.cm->start_battle = [](const BattleRequest&) { return true; };
        const uint32_t fc = w.fleet(rC, pUnder);
        ObjectHandle hero{};
        for (ObjectHandle m : w.sim.fleets()[fc].contents)
            if (w.store.type(m) == static_cast<objects::TypeIndex>(tCorvette)) hero = m;
        w.arrive_at_b();
        CHECK(w.cm->battle_active());
        BattleResult res;
        res.winner = pEmpire;
        res.destroyed = {hero};
        const auto hero_id = static_cast<int32_t>(w.store.id(hero));
        w.sim.set_emit_events(true);
        w.cm->finish_battle(res);
        CHECK(!w.store.alive(hero) && w.sim.respawns_pending(rB).size() == 1);
        int32_t kill_value = -1;  // a fought battle's loss goes through 0x2b5360 -> 0x3a01f0: STORY_DEFEAT_HERO stays
        for (const GalacticEvent& e : w.sim.events())
            if (e.kind == GalacticEventKind::ObjectDestroyed && e.object == hero_id) kill_value = e.value;
        CHECK(kill_value == 0);
    }
    {  // Respawn_Whole_Team_When_Killed (§9 / §13 TRANSPORT branch): a company with a dead flagged member is lost whole;
       // an unflagged member's death or a squadron holder (TEAM branch) keeps it.
       // ledger: verifies GameObjectType.Respawn_Whole_Team_When_Killed
        ConflictRules cr = make_conflict_rules();
        cr.types[tInfantry].company = true;  // Droids_Team: Droid_R2D2 (flagged), Droid_C3P0
        cr.types[tCorvette].respawn_whole_team = true;
        const uint32_t flagged[] = {tCorvette}, plain[] = {tFrigate};
        CHECK(!company_team_lost(cr, tInfantry, flagged));  // not a hero: never reaches 0x3a01f0
        cr.types[tCorvette].hero = true;
        CHECK(company_team_lost(cr, tInfantry, flagged) && !company_team_lost(cr, tInfantry, plain));
        CHECK(!company_team_lost(cr, tInfantry, {}) && !company_team_lost(cr, tFighters, flagged));
    }
}

// BT §4.4 "Loss records for carried units": a space auto-resolve records one loss per carried unit killed by the
// transport roll (the port's one-unit transports, ar_cargo_), plus one per combatant killed by the survival roll.
void test_cargo_losses() {
    World w({{pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate},
             {pUnder, rC, tInfantry}, {pUnder, rC, tInfantry}, {pUnder, rC, tInfantry}},
            false);
    std::vector<objects::ObjectHandle> ground;
    for (objects::ObjectHandle h : w.sim.planets()[rC].surface)
        if (w.store.alive(h) && w.store.owner(h) == pUnder) ground.push_back(h);
    if (!ground.empty()) CHECK(w.sim.launch_units(pUnder, rC, ground) == commands::RejectReason::None);
    std::vector<objects::ObjectHandle> all;
    for (int32_t p : {pEmpire, pUnder})
        for (PlanetIndex pl : {rB, rC})
            for (uint32_t f : w.sim.fleets_at(pl, p))
                for (objects::ObjectHandle h : w.sim.fleets()[f].contents) all.push_back(h);
    std::vector<int32_t> owner;
    std::vector<uint8_t> is_ground;
    for (objects::ObjectHandle h : all) {  // recorded before the battle: dead handles are not read
        owner.push_back(w.store.owner(h));
        is_ground.push_back(w.rules.types[w.store.type(h)].kind == UnitKind::GroundUnit ? 1 : 0);
    }
    uint32_t cargo_in_orbit = 0;
    for (uint8_t g : is_ground) cargo_in_orbit += g;
    CHECK(all.size() == 7 && cargo_in_orbit == 3);
    const std::vector<uint32_t> movers = w.sim.fleets_at(rC, pUnder);
    for (uint32_t f : movers) CHECK(w.sim.move_fleet(pUnder, f, rB) == commands::RejectReason::None);
    for (int n = 0; n < 2000 && w.cm->log().empty(); ++n) w.sim.update();
    CHECK(w.cm->log().size() == 1);
    if (w.cm->log().size() != 1) return;
    const ConflictLogEntry& e = w.cm->log()[0];
    CHECK(e.kind == ConflictKind::Space && e.how == 1 && e.attacker == pUnder && e.winner == pEmpire);
    uint32_t dead_att = 0, dead_def = 0, dead_cargo = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        if (w.store.alive(all[i])) continue;
        (owner[i] == pUnder ? dead_att : dead_def)++;
        dead_cargo += is_ground[i];
    }
    // Loser cargo k = 3: m = round(2/3 x 3) = 2 survive, 1 dies in the transport roll and is recorded.
    CHECK(dead_cargo == 1);
    CHECK(e.attacker_losses == dead_att && e.defender_losses == dead_def);
}

// a2m r2 (legacy docs/re/A2M_R2_RE_B.md §2): the galactic auto-resolve bounty. The Underworld (Benefits_From_Corruption) attacks
// the Empire at B. Each dying object pays its killer (the other side) its own rounded type bounty, then one bounty per
// squadron member, then a carried company's transport, one add_credits per object, notify 0:
// - case A: the killer's faction benefits from corruption and the battle planet is Racketeering-corrupted (mode 1); a
//   Racketeering planet elsewhere pays nothing (mode 2); without the faction flag nothing is paid (mode 0);
// - case B, roles swapped (mode 3: the Empire's faction benefits, the Underworld's does not): an Empire object killed by
//   the owner of a NalHutta planet (the Underworld holds C) pays that owner; B is not Racketeering.
// The battle itself (RNG, losses) is the same in every mode, so a twin world gives the expected credit difference.
void test_auto_resolve_bounty() {
    const std::vector<StartingForce> forces = {{pEmpire, rB, tCorvette}, {pEmpire, rB, tFighters}, {pEmpire, rB, tInfantry},
                                               {pEmpire, rB, tInfantry}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate},
                                               {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}};
    struct Run {
        float under = 0.0f, empire = 0.0f;
        int64_t expected_under = 0, expected_empire = 0;  // bounty of the dead objects (records taken before the battle)
        uint32_t dead = 0;
        uint64_t log_digest = 0;
        int64_t log_under = -1, log_empire = -1;  // #1150: the log entry's bounty per side (the battle-end salvage)
    };
    auto run = [&forces](int mode) {
        World w(forces, false);
        w.rules.factions[1].benefits_from_corruption = mode == 1 || mode == 2;
        w.rules.factions[0].benefits_from_corruption = mode == 3;
        w.rules.types[tInfantry].company_transport = tUpgrade;
        w.crules.types[tUpgrade].bounty = 40;     // the "transport"
        w.crules.types[tCorvette].bounty = 50;
        w.crules.types[tFighters].bounty = 7;     // the holder pays nothing itself [port], its 2 corvette members do
        w.crules.types[tInfantry].bounty = 5;
        w.crules.types[tFrigate].bounty = 250;
        if (mode == 1) w.sim.set_corruption(rB, kCorruptionRacketeering, pUnder);
        if (mode == 2) w.sim.set_corruption(rC, kCorruptionRacketeering, pUnder);
        if (mode == 3) w.crules.nalhutta_types = {tPlanetC};  // the Underworld owns C
        // Empire infantry into orbit of B (cargo of the space battle).
        std::vector<objects::ObjectHandle> ground;
        for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
            if (w.store.alive(h) && w.store.owner(h) == pEmpire) ground.push_back(h);
        CHECK(ground.size() == 2);
        if (!ground.empty()) CHECK(w.sim.launch_units(pEmpire, rB, ground) == commands::RejectReason::None);
        std::vector<objects::ObjectHandle> all;
        std::vector<int64_t> value;
        std::vector<int32_t> owner;
        for (int32_t pl : {pEmpire, pUnder})
            for (PlanetIndex at : {rB, rC})
                for (uint32_t f : w.sim.fleets_at(at, pl))
                    for (objects::ObjectHandle h : w.sim.fleets()[f].contents) {
                        all.push_back(h);
                        owner.push_back(pl);
                        const uint32_t t = static_cast<uint32_t>(w.store.type(h));
                        value.push_back(t == tCorvette ? 50 : t == tFighters ? 2 * 50 : t == tInfantry ? 5 + 40 : t == tFrigate ? 250 : 0);
                    }
        CHECK(all.size() == 8);
        const float u0 = w.sim.players()[pUnder].account.credits, e0 = w.sim.players()[pEmpire].account.credits;
        w.arrive_at_b();
        Run r;
        CHECK(w.cm->log().size() == 1);
        if (!w.cm->log().empty()) {
            const ConflictLogEntry& le = w.cm->log().back();
            r.log_under = le.attacker == pUnder ? le.attacker_bounty : le.defender_bounty;
            r.log_empire = le.attacker == pEmpire ? le.attacker_bounty : le.defender_bounty;
        }
        for (size_t i = 0; i < all.size(); ++i)
            if (!w.store.alive(all[i])) {
                (owner[i] == pEmpire ? r.expected_under : r.expected_empire) += value[i];
                ++r.dead;
            }
        r.under = w.sim.players()[pUnder].account.credits - u0;
        r.empire = w.sim.players()[pEmpire].account.credits - e0;
        StateHasher h;
        w.cm->hash(h);
        r.log_digest = h.digest();
        return r;
    };
    const Run plain = run(0), paid = run(1), elsewhere = run(2), hutta = run(3);
    for (const Run* o : {&paid, &elsewhere, &hutta})
        CHECK(plain.log_digest == o->log_digest && plain.dead == o->dead);  // same battle
    CHECK(plain.dead > 0 && paid.expected_under > 0);
    CHECK(paid.under - plain.under == static_cast<float>(paid.expected_under));
    CHECK(paid.empire == plain.empire);  // the Empire neither benefits nor owns NalHutta
    CHECK(elsewhere.under == plain.under && elsewhere.empire == plain.empire);
    CHECK(hutta.under - plain.under == static_cast<float>(hutta.expected_under));  // case B
    CHECK(hutta.empire == plain.empire);  // B is not Racketeering: the Empire's case A pays nothing
    // #1150: the log entry carries what each side was paid (unhashed: the digests above match), as the credits moved.
    CHECK(plain.log_under == 0 && plain.log_empire == 0);
    CHECK(paid.log_under == paid.expected_under && paid.log_empire == 0);
    CHECK(elsewhere.log_under == 0 && hutta.log_under == hutta.expected_under && hutta.log_empire == 0);
    std::printf("auto-resolve bounty: %u objects dead, Underworld +%.1f, NalHutta owner +%.1f\n", paid.dead,
                static_cast<double>(paid.under - plain.under), static_cast<double>(hutta.under - plain.under));
}

// q6 t18 (AI_GALACTIC_TOKENS §9.12, BT §1.6): the overrun side strengths 0x2ab880, float. Space: the side's orbit combat
// units, the defender + the starbase type of the planet's level. Ground: the side's surface units, the attacker + its orbit
// fleets' ground cargo, the defender + every ground structure + the persisted records with a typed, resolvable type.
void test_overrun_strength() {
    World w({{pEmpire, rB, tSB1}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tInfantry}, {pEmpire, rB, tBarracks},
             {pUnder, rC, tFrigate}, {pUnder, rC, tCorvette}, {pUnder, rC, tInfantry}},
            false);
    ConflictInfo sb;
    sb.kind = ConflictKind::Space;
    sb.planet = rB;
    sb.attacker = pUnder;
    sb.defender = pEmpire;
    CHECK(w.cm->overrun_strength(sb, true, true) == 1300.0f);  // frigate 1000 + SB_1 (level 1) 300
    CHECK(w.cm->overrun_strength(sb, false, true) == 0.0f);
    ConflictInfo lb = sb;
    lb.kind = ConflictKind::Land;
    CHECK(w.cm->overrun_strength(lb, true, false) == 300.0f);  // infantry 100 + barracks 200
    if (std::vector<PersistedBuiltObject>* recs = w.sim.built_objects(rB)) {
        recs->push_back({tInfantry, 1.0f, 2.0f, 0.0f, 0, 0});  // typed: + 100
        recs->push_back({tPlanetA, 1.0f, 2.0f, 0.0f, 0, 0});   // no category: skipped
        recs->push_back({kNoIndex, 1.0f, 2.0f, 0.0f, 0, 0});   // no type: skipped
    }
    CHECK(w.cm->overrun_strength(lb, true, false) == 400.0f);
    ConflictInfo lc = lb;  // the Underworld at C as the attacker: its surface infantry, then the same unit as orbit cargo
    lc.planet = rC;
    CHECK(w.cm->overrun_strength(lc, false, false) == 100.0f);
    std::vector<objects::ObjectHandle> ground;
    for (objects::ObjectHandle h : w.sim.planets()[rC].surface)
        if (w.store.alive(h) && w.store.owner(h) == pUnder) ground.push_back(h);
    if (!ground.empty()) CHECK(w.sim.launch_units(pUnder, rC, ground) == commands::RejectReason::None);
    CHECK(w.cm->overrun_strength(lc, false, false) == 100.0f);  // carried by its fleet in orbit
    CHECK(w.cm->overrun_strength(lc, true, false) == 0.0f);     // the Empire has nothing at C
    ConflictInfo sc = lc;
    sc.kind = ConflictKind::Space;
    CHECK(w.cm->overrun_strength(sc, false, true) == 1400.0f);  // frigate + corvette, not the cargo
    CHECK(w.cm->overrun_strength(sc, true, true) == 0.0f);      // no starbase level at C
    ConflictInfo bad = sb;
    bad.planet = kInvalidPlanet;
    CHECK(w.cm->overrun_strength(bad, true, true) == 0.0f);
    // Decide: with Overrun_Auto_Resolve_Multiple (synthetic 3; vanilla 0 = off) a human defender's battle against a much
    // weaker attacker is auto-resolved (BT §1.6); without it the human's Fight choice starts the battle.
    // mcx4 t07 (MCX4_RE_ANSWERS_GALACTIC Q7.6): the auto-resolve lock (story_lock: the story's +0x41 / RESTRICT list,
    // or the campaign's Is_Autoresolve_Allowed false) suppresses the overrun check, so the human fights. #472: so does the
    // game option "never" (ConflictConfig::overrun_check false, the same flag 0x2b9a11); `locked` 2 is that case.
    for (const auto& [multiple, locked] : {std::pair{0.0f, 0}, std::pair{3.0f, 0}, std::pair{3.0f, 1}, std::pair{3.0f, 2}}) {
        World h({{pEmpire, rB, tSB1}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate},
                 {pUnder, rC, tCorvette}},
                true);
        h.crules.overrun_multiple = multiple;
        if (locked == 1) h.cm->story_lock = [](const ConflictInfo&) { return true; };
        if (locked == 2) h.cm->config().overrun_check = false;
        h.cm->config().human_choice = BattleChoice::Fight;
        int started = 0;
        h.cm->start_battle = [&started](const BattleRequest&) {
            ++started;
            return true;
        };
        h.arrive_at_b();  // 3300 vs 400
        if (multiple == 0.0f || locked != 0) {
            CHECK(started == 1 && h.cm->battle_active());
        } else {
            CHECK(started == 0 && !h.cm->battle_active());
            CHECK(h.cm->log().size() == 1 && h.cm->log()[0].how == 1);
        }
    }
    std::printf("overrun strength: space 1300 / 0, ground defender 300 -> 400 with records, attacker cargo 100, overrun "
                "multiple 3 auto-resolves a human battle\n");
}

// mcx4 t09 (legacy docs/re/MCX4_T09_RE_ANSWERS.md Q3, Q5): the banner's one-button test 0x3ca480. AlwaysBypassAutoResolve locks
// every conflict, land and space, in any campaign; Prevents_Story_Campaign_Autoresolve on a unit of either side in orbit
// (or a squadron member of one) locks only a space conflict and only in an Is_Story_Campaign campaign. Neither is the
// story lock, so neither suppresses the overrun check.
// ledger: verifies GameConstants.AlwaysBypassAutoResolve
// ledger: verifies GameObjectType.Prevents_Story_Campaign_Autoresolve
void test_autoresolve_bypass_rules() {
    std::printf("  mcx4: AlwaysBypassAutoResolve / Prevents_Story_Campaign_Autoresolve\n");
    for (const bool story : {false, true}) {
        World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}}, true, true, story);
        ConflictInfo sp;
        sp.kind = ConflictKind::Space;
        sp.planet = rB;
        sp.attacker = pUnder;
        sp.defender = pEmpire;
        ConflictInfo lp = sp;
        lp.kind = ConflictKind::Land;
        CHECK(!w.cm->autoresolve_locked(sp) && !w.cm->autoresolve_locked(lp) && !w.cm->story_autoresolve_unit(sp));
        w.crules.types[tCorvette].prevents_story_autoresolve = true;  // at C, not in the conflict
        CHECK(!w.cm->story_autoresolve_unit(sp));
        w.crules.types[tFrigate].members = {{tCorvette, 2}};  // a squadron member of the defender's frigate at B
        CHECK(w.cm->story_autoresolve_unit(sp));
        w.crules.types[tFrigate].members.clear();
        w.crules.types[tCorvette].prevents_story_autoresolve = false;
        CHECK(!w.cm->story_autoresolve_unit(sp));
        w.crules.types[tFrigate].prevents_story_autoresolve = true;   // the defender's frigate at B
        CHECK(w.cm->story_autoresolve_unit(sp));
        CHECK(w.cm->autoresolve_locked(sp) == story && !w.cm->autoresolve_locked(lp));
        ConflictInfo other = sp;  // a third player's conflict at B: the Empire's frigate is not a side's unit
        other.defender = pNeutral;
        CHECK(!w.cm->story_autoresolve_unit(other));
        w.crules.types[tFrigate].prevents_story_autoresolve = false;
        w.crules.always_bypass_autoresolve = true;
        CHECK(w.cm->autoresolve_locked(sp) && w.cm->autoresolve_locked(lp));
        CHECK(!w.cm->story_locked(sp) && !w.cm->story_locked(lp));
        w.crules.always_bypass_autoresolve = false;
        // mcx4 t20 (legacy docs/re/MCX4_T09_RE_ANSWERS.md Q5, fleet data +0x95): a flagged unit that joins the defender's fleet
        // sets the fleet's lock; the lock stays after the unit is gone (the frigate's fleet still holds the lock).
        w.rules.types[tCorvette].prevents_story_autoresolve = true;
        const uint32_t fb = w.fleet(rB, pEmpire);
        CHECK(fb != kNoFleet && !w.sim.fleets()[fb].story_autoresolve_lock);
        const ObjectHandle joined = w.sim.spawn_unit(pEmpire, rB, tCorvette);  // its own fleet (#1022), merged into fb
        const auto oid = [&w](ObjectHandle h) { return static_cast<uint32_t>(w.store.id(h)); };
        CHECK(w.sim.execute(pEmpire, fleet_management_event(kFleetMerge, oid(w.sim.fleets()[fb].object),
                                                            oid(w.sim.fleets()[w.sim.fleet_containing(joined)].object), commands::kNoObject)) ==
              commands::RejectReason::None);
        CHECK(w.sim.fleet_containing(joined) == fb && w.sim.fleets()[fb].story_autoresolve_lock);
        CHECK(w.sim.destroy_object(joined) && w.sim.fleets()[fb].alive);
        w.rules.types[tCorvette].prevents_story_autoresolve = false;
        CHECK(w.cm->story_autoresolve_unit(sp) && w.cm->autoresolve_locked(sp) == story);
        ByteWriter bw;
        w.sim.write(bw);
        const std::vector<uint8_t> bytes = bw.bytes();
        World w2({{pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}}, true, true, story);
        w2.store = w.store;  // ObjectStore::read stand-in (test_save.cpp)
        w2.ids.set_next(w.ids.next());
        ByteReader br(bytes);
        CHECK(w2.sim.read(br) && w2.sim.fleets()[fb].story_autoresolve_lock);  // saved (galactic v11)
    }
}

// mcx4 t22 (legacy docs/re/MCX4_RE_ANSWERS_TACTICAL.md §13, the battle end 0x2b5360 removes the members marked lost): a
// company that survives a fought battle with members dead keeps only its survivors (BattleResult::survivors -> the
// galaxy's record, saved in galactic v12, hashed once set, dropped when the company dies; the full list clears it).
void test_company_survivors() {
    std::printf("  mcx4 t22: company survivors after a fought battle\n");
    World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}, {pUnder, rC, tFrigate}}, true);
    w.rules.types[tInfantry].company_units = {tFrigate, tFrigate, tCorvette};  // a stand-in company type
    w.cm->config().human_choice = BattleChoice::Fight;
    w.cm->start_battle = [](const BattleRequest&) { return true; };
    const ObjectHandle co = w.sim.spawn_unit(pEmpire, rB, tInfantry);
    CHECK(w.store.alive(co) && w.sim.company_survivors(co) == nullptr);
    StateHasher h0;
    w.sim.hash_state(h0);
    w.arrive_at_b();
    CHECK(w.cm->battle_active());
    BattleResult res;
    res.winner = pEmpire;
    res.survivors = {{co, {tFrigate, tCorvette}}};
    w.cm->finish_battle(res);
    const std::vector<uint32_t>* left = w.sim.company_survivors(co);
    CHECK(left && *left == (std::vector<uint32_t>{tFrigate, tCorvette}));
    // The lost member is reported (ObjectDestroyed value 2, its type, the company's id): the story's STORY_DESTROY /
    // STORY_DEFEAT_HERO, as 0x2b5360 runs it through 0x3a01f0.
    uint32_t lost_events = 0;
    for (const GalacticEvent& e : w.sim.events())
        if (e.kind == GalacticEventKind::ObjectDestroyed && e.value == 2)
            lost_events += e.type == tFrigate && e.object == static_cast<int32_t>(w.store.id(co)) ? 1u : 100u;
    CHECK(lost_events == 1);
    const ArCombatant ac = make_ar_combatant(w.rules, w.crules, tInfantry, pEmpire, false, 1, left);  // auto-resolve: survivors
    // #193: one piece, the survivors' summed P (frigate 1000 + corvette 400) and their categories
    CHECK(ac.pieces.size() == 1 && ac.pieces[0].type == tInfantry && ac.pieces[0].power == 1400.0f && ac.shot.power == 1400.0f);
    CHECK(w.sim.company_members(co) == *left);
    ByteWriter bw;
    w.sim.write(bw);
    World w2({{pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}, {pUnder, rC, tFrigate}}, true);
    w2.store = w.store;  // ObjectStore::read stand-in (test_save.cpp)
    w2.ids.set_next(w.ids.next());
    ByteReader br(bw.bytes());
    CHECK(w2.sim.read(br));
    const std::vector<uint32_t>* back = w2.sim.company_survivors(co);
    CHECK(back && *back == *left);  // saved (galactic v12)
    StateHasher h1, h2;
    w.sim.hash_state(h1);
    w2.sim.hash_state(h2);
    CHECK(h1.digest() == h2.digest() && h1.digest() != h0.digest());
    w.sim.set_company_survivors(co, {tFrigate, tFrigate, tCorvette});  // the full list: the record goes
    CHECK(w.sim.company_survivors(co) == nullptr);
    w.sim.set_company_survivors(co, {tCorvette});
    CHECK(w.sim.destroy_object(co) && w.sim.company_survivors(co) == nullptr);
}

// mcx4 t05 (legacy docs/re/MCX4_T10_RE_ANSWERS.md §8, 0x48eb10 step 1): a type with Respawn_Tied_To_Structure respawns only
// while its owner has more live objects of that structure type than of its own type.
// ledger: verifies GameObjectType.Respawn_Tied_To_Structure
void test_respawn_tied_to_structure() {
    std::printf("  mcx4 t05: Respawn_Tied_To_Structure\n");
    World w({{pEmpire, rB, tFrigate}, {pEmpire, rB, tBarracks}, {pUnder, rC, tCorvette}}, true);
    w.rules.types[tCorvette].respawn_tied_to_structure = tBarracks;
    const ObjectHandle hero = w.sim.spawn_unit(pEmpire, rB, tCorvette);
    CHECK(w.store.alive(hero));
    CHECK(w.store.alive(w.sim.spawn_unit(pEmpire, rB, tCorvette)));  // a second Corvette (the dying one is not counted)
    CHECK(!w.sim.schedule_hero_respawn(hero, rB, 10.0f));  // 1 Barracks, 1 other Corvette: refused
    CHECK(w.sim.respawns_pending(rB).empty());
    CHECK(w.store.alive(w.sim.spawn_unit(pEmpire, rB, tBarracks)));
    CHECK(w.sim.schedule_hero_respawn(hero, rB, 10.0f) && w.sim.respawns_pending(rB).size() == 1);  // 2 > 1
}

// Check orbit contents inside the hook, before the manager can deduplicate requests or merge fleets.
void test_conflict_gather_order() {
    struct Probe final : ConflictHooks {
        explicit Probe(GalacticSim& s) : sim(s) {}
        GalacticSim& sim;
        int calls = 0;
        void on_space_conflict(PlanetIndex planet, int32_t attacker) override {
            ++calls;
            CHECK(planet == rB && attacker == pUnder);
            CHECK(sim.fleets_at(rB, pUnder).size() == 2);
        }
        bool on_invade(int32_t, PlanetIndex, std::span<const objects::ObjectHandle>) override { return false; }
        void on_service_tail() override {}
    };
    for (bool hostile : {false, true}) {
        World w({{pEmpire, rB, hostile ? tFrigate : tBarracks}, {pUnder, rC, tFrigate}, {pUnder, rA, tCorvette}}, true);
        Probe probe(w.sim);
        w.sim.set_conflict_hooks(&probe);
        const uint32_t lead = w.fleet(rC, pUnder);
        const uint32_t tail = w.fleet(rA, pUnder);
        if (lead == kNoFleet || tail == kNoFleet) {
            CHECK(false);
            continue;
        }
        CHECK(w.sim.move_fleet(pUnder, lead, rB) == commands::RejectReason::None);
        for (int i = 0; i < 2000 && w.sim.fleets()[lead].position.x > 70.0f; ++i) w.sim.update();
        CHECK(w.sim.move_fleet(pUnder, tail, rB) == commands::RejectReason::None);
        for (int i = 0; i < 2000 && w.sim.fleets()[lead].moving; ++i) w.sim.update();
        CHECK(w.sim.fleets()[tail].moving == !hostile);
        for (int i = 0; i < 2000; ++i) w.sim.update();
        CHECK(probe.calls == (hostile ? 1 : 0));
        CHECK(w.sim.fleets_at(rB, pUnder).size() == 2);
        w.sim.set_conflict_hooks(nullptr);
    }
}

// #1617: a victorious fleet must be able to land without fighting the primary base again.
void test_defeated_starbase_removed() {
    enum class Structure { Ground, Orbital, Captured };
    for (auto kind : {Structure::Ground, Structure::Orbital, Structure::Captured}) {
        const bool orbital = kind != Structure::Ground;
        World w({{pEmpire, rB, tSB1}, {pEmpire, rB, tBarracks}, {pEmpire, rB, tInfantry},
                 {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, false);
        w.crules.auto_resolve.loser_attrition = 0.0f;
        w.rules.types[tBarracks].dummy = orbital ? kDummyOrbitalStructure : kDummyGroundStructure;
        const auto& planet = w.sim.planets()[rB];
        const auto base = planet.starbase;
        CHECK(w.store.alive(base) && planet.structures.size() == 1);
        if (kind == Structure::Captured && !planet.structures.empty()) {
            // A zero-power marker does not roll. It still belongs to the planet's orbital list.
            w.rules.types[tBarracks].ai_combat_power = 0.0f;
            CHECK(w.store.set_owner(planet.structures.front(), pUnder));
        }
        w.arrive_at_b();
        const auto& log = w.cm->log();
        CHECK(log.size() == 1 && log.front().winner == pUnder);
        CHECK(!log.empty() && log.front().defender_losses == (kind == Structure::Orbital ? 2u : 1u));
        CHECK(!log.empty() && log.front().attacker_losses == (kind == Structure::Captured ? 1u : 0u));
        CHECK(!w.store.alive(base) && planet.starbase_level == 0);
        CHECK(planet.structures.empty() == orbital);
        CHECK(planet.surface.size() == 1 && w.store.owner(planet.surface.front()) == pEmpire);
        w.sim.update();  // recompute control after removal of the captured structure
        CHECK(planet.owner == pEmpire);
        int cleared = 0;
        for (const auto& ev : w.sim.events())
            if (ev.kind == GalacticEventKind::StarbaseLevelChanged && ev.planet == rB && ev.value == 0) ++cleared;
        CHECK(cleared == 1);
    }
}

// #1617: the first conflict collects fleets targeting B before constructing the roster.
// None of the trailing forces is near B when the first ship arrives.
void test_conflict_gathers_incoming() {
    enum class Route { Attack, Defend, ThirdParty, EarlierHop, PassingThrough, Revisit, Hidden, HiddenLead, HiddenDefender };
    for (const auto route : {Route::Attack, Route::Defend, Route::ThirdParty, Route::EarlierHop,
                             Route::PassingThrough, Route::Revisit, Route::Hidden, Route::HiddenLead, Route::HiddenDefender}) {
        const int32_t owner = route == Route::Defend ? pEmpire : route == Route::ThirdParty ? pNeutral : pUnder;
        auto setup = make_setup({{pEmpire, rB, tFrigate}, {pEmpire, rB, tBarracks}, {pUnder, rC, tFrigate}, {owner, rA, tCorvette}}, true);
        if (route == Route::EarlierHop) alamo::test::GalaxySetupBuilder(setup, "S10").route("A_C", rA, rC);
        World w(std::move(setup));
        w.cm->config().human_choice = BattleChoice::Fight;
        BattleRequest got;
        int started = 0;
        w.cm->start_battle = [&](const BattleRequest& request) {
            got = request;
            ++started;
            return true;
        };
        const uint32_t lead = w.fleet(rC, pUnder);
        const uint32_t tail = w.fleet(rA, owner);
        CHECK(lead != kNoFleet && tail != kNoFleet);
        if (lead == kNoFleet || tail == kNoFleet) continue;
        CHECK(w.sim.move_fleet(pUnder, lead, rB) == commands::RejectReason::None);
        for (int i = 0; i < 2000 && w.sim.fleets()[lead].position.x > 70.0f; ++i) w.sim.update();
        CHECK(w.sim.fleets()[lead].moving);
        std::vector<PlanetIndex> path{rA, rB};
        if (route == Route::EarlierHop) path.insert(path.begin() + 1, rC);
        if (route == Route::PassingThrough || route == Route::Revisit) path.push_back(rC);
        if (route == Route::Revisit) path.push_back(rB);
        if (route == Route::Hidden || route == Route::HiddenLead || route == Route::HiddenDefender) {
            const auto hidden = route == Route::Hidden ? tail : route == Route::HiddenLead ? lead : w.fleet(rB, pEmpire);
            for (auto unit : w.sim.fleets()[hidden].contents) w.sim.set_galactic_stealth(unit, true);
        }
        CHECK(w.sim.move_fleet_path(owner, tail, path) == commands::RejectReason::None);
        if (route == Route::HiddenLead || route == Route::HiddenDefender) {
            for (int i = 0; i < 2000 && w.sim.fleets()[lead].moving; ++i) w.sim.update();
            CHECK(w.sim.fleets()[lead].planet == rB);
            CHECK(started == 0);
            CHECK(w.sim.fleets()[tail].moving);
            continue;
        }
        for (int i = 0; i < 2000 && !started; ++i) w.sim.update();
        CHECK(started == 1 && got.info.planet == rB && got.forces.size() == 2);
        if (got.forces.size() != 2) continue;
        const bool attacks = route == Route::Attack || route == Route::Revisit || route == Route::Hidden;
        const bool joins = attacks || route == Route::Defend;
        const auto& f = w.sim.fleets()[tail];
        CHECK(f.moving != joins);
        CHECK(got.forces[0].start.size() == (route == Route::Defend ? 2u : 1u));
        CHECK(got.forces[1].start.size() == (attacks ? 2u : 1u));
        if (joins) {
            CHECK(f.planet == rB && f.hop_speed == 0.0f && f.path.empty() && f.path_index == 0);
            CHECK(f.position.x == 60.0f && w.store.position(f.object).x == 60.0f);
        }
        int arrivals = 0;
        for (const auto& ev : w.sim.events())
            if (ev.kind == GalacticEventKind::FleetArrived && ev.fleet == tail) {
                CHECK(ev.planet == rB && ev.other_planet == rA && ev.value == kArriveFinal);
                ++arrivals;
            }
        CHECK(arrivals == (route == Route::Hidden ? 1 : 0));
    }
}

void test_human_fight() {
    World w({{pEmpire, rA, tFrigate}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tCorvette}, {pUnder, rC, tFrigate}}, true);
    w.cm->config().human_choice = BattleChoice::Fight;
    BattleRequest got;
    int started = 0;
    w.cm->start_battle = [&](const BattleRequest& r) {
        got = r;
        ++started;
        return true;
    };
    w.arrive_at_b();
    CHECK(started == 1 && w.cm->battle_active());
    CHECK(got.info.planet == rB && got.info.attacker == pUnder && got.info.defender == pEmpire);
    CHECK(got.forces.size() == 2 && got.forces[0].player == pEmpire && got.forces[1].player == pUnder);
    CHECK(got.forces[0].start.size() == 2 && got.forces[1].start.size() == 1);
    if (got.forces.size() != 2 || got.forces[0].start.size() < 2 || got.forces[1].start.empty()) return;
    CHECK(got.map == "_Space_Temperate1.ted");  // no planet map field, no picker: fallback
    CHECK(w.sim.planets()[rB].in_battle && !w.sim.paused());
    // Battle: the attacker loses its frigate; the defender lost the corvette.
    BattleResult res;
    res.winner = pEmpire;
    res.destroyed = {got.forces[1].start[0], got.forces[0].start[1]};
    w.cm->finish_battle(res);
    CHECK(!w.cm->battle_active() && w.cm->space_queue().empty());
    CHECK(w.cm->log().size() == 1 && w.cm->log()[0].how == 2 && w.cm->log()[0].attacker_losses == 1 &&
          w.cm->log()[0].defender_losses == 1);
    CHECK(!w.store.alive(got.forces[1].start[0]) && !w.store.alive(got.forces[0].start[1]));
    CHECK(w.store.alive(got.forces[0].start[0]));
    CHECK(!w.sim.planets()[rB].in_battle);
}

// [port: Gabriel 2026-11-30] a galactic space attack: the attacker's fleet lead (#515) jumps in alone and the rest of its
// fleet waits in the reserve for the player to bring in; without a lead the cap split starts everything that fits.
void test_attacker_fleet_lead_first() {
    for (const bool with_lead : {true, false}) {
        World w({{pEmpire, rA, tFrigate}, {pEmpire, rA, tCorvette}, {pEmpire, rA, tCorvette}, {pUnder, rB, tFrigate}}, true);
        w.cm->config().human_choice = BattleChoice::Fight;
        BattleRequest got;
        int started = 0;
        w.cm->start_battle = [&](const BattleRequest& r) {
            got = r;
            ++started;
            return true;
        };
        const uint32_t f = w.fleet(rA, pEmpire);
        CHECK(f != kNoFleet);
        if (f == kNoFleet) continue;
        objects::ObjectHandle lead;
        if (with_lead) {
            for (objects::ObjectHandle m : w.sim.fleets()[f].contents)
                if (!w.store.alive(lead) && static_cast<uint32_t>(w.store.type(m)) == tCorvette) lead = m;
            CHECK(w.sim.execute(pEmpire, commands::ev::set_gui_index(static_cast<uint32_t>(w.store.id(lead)), commands::kPathfinderGuiIndex)) ==
                  commands::RejectReason::None);
        }
        const PlanetIndex hop[] = {rA, rB};
        CHECK(w.sim.move_fleet_path(pEmpire, f, hop) == commands::RejectReason::None);
        for (int n = 0; n < 2000 && w.sim.fleets()[f].alive && w.sim.fleets()[f].moving; ++n) w.sim.update();
        CHECK(started == 1);
        CHECK(got.forces.size() == 2);
        if (got.forces.size() != 2) continue;
        const BattleForces& a = got.forces[1];
        std::printf("attacker fleet lead %s: start %zu reserve %zu\n", with_lead ? "set" : "unset", a.start.size(), a.reserve.size());
        CHECK(a.player == pEmpire);
        if (with_lead) CHECK(a.start.size() == 1 && a.start[0] == lead && a.reserve.size() == 2);
        else CHECK(a.start.size() == 3 && a.reserve.empty());
        CHECK(got.forces[0].start.size() == 1);  // the defender's frigate is already there
    }
}

// cu8f t03 (CU8F_T03_T05_RE §1.3 / §1.4): the picker runs whenever the planet type names no map, with the planet's stored
// pick as the preferred name and the defender's map faction; its answer is stored back every time, an empty one included.
void test_map_picker_store() {
    World w({{pEmpire, rA, tFrigate}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tCorvette}, {pUnder, rC, tFrigate}}, true);
    w.cm->config().human_choice = BattleChoice::Fight;
    struct Call {
        bool space;
        int32_t terrain, faction, base_level;
        std::string preferred;
    };
    std::vector<Call> calls;
    std::vector<std::string> answers = {"PICK_A", "", "PICK_B"};
    w.cm->pick_map = [&](bool space, int32_t terrain, int32_t faction, int32_t base_level, const std::string& preferred) {
        calls.push_back({space, terrain, faction, base_level, preferred});
        return calls.size() <= answers.size() ? answers[calls.size() - 1] : std::string();
    };
    BattleRequest got;
    w.cm->start_battle = [&](const BattleRequest& r) {
        got = r;
        return true;
    };
    w.arrive_at_b();
    CHECK(w.cm->battle_active() && calls.size() == 1);
    if (calls.size() != 1 || got.forces.size() != 2 || got.forces[1].start.empty()) return;
    const uint32_t ef = w.sim.players()[static_cast<size_t>(pEmpire)].faction;
    CHECK(calls[0].space && calls[0].terrain == 0 && calls[0].preferred.empty());
    CHECK(calls[0].faction == w.crules.faction(ef).map_faction);
    CHECK(got.map == "PICK_A");
    BattleResult res;
    res.winner = pEmpire;
    res.destroyed = {got.forces[1].start[0]};
    w.cm->finish_battle(res);
    CHECK(!w.cm->battle_active());
    // Second battle at B: the stored pick is the preferred name; the empty answer gives the fallback map and is stored.
    ConflictManager::LinkedBattle lb;
    lb.kind = ConflictKind::Space;
    lb.planet = rB;
    lb.attacker = pUnder;
    lb.defender = pEmpire;
    CHECK(w.cm->start_linked(lb));
    CHECK(calls.size() == 2 && got.map == "_Space_Temperate1.ted");
    if (calls.size() == 2) CHECK(calls[1].preferred == "PICK_A");
    BattleResult res2;
    res2.winner = pEmpire;
    w.cm->finish_battle(res2);
    CHECK(w.cm->start_linked(lb));
    CHECK(calls.size() == 3 && got.map == "PICK_B");
    if (calls.size() == 3) CHECK(calls[2].preferred.empty());  // the miss cleared the earlier pick
    std::printf("map picker: preferred = the stored pick, answer stored back (empty included), fallback on a miss\n");
}

void test_human_retreat_after_battle() {
    // The attacker loses with survivors left in reserve: its fleet retreats (OI galactic, TACTICAL_GAPS 4.5: nobody
    // controls an orbit or holds a base, so the nearest neutral-owned planet wins: A (60) - C is Underworld's).
    World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}, {pUnder, rC, tCorvette}}, true);
    w.cm->config().human_choice = BattleChoice::Fight;
    BattleRequest got;
    w.cm->start_battle = [&](const BattleRequest& r) {
        got = r;
        return true;
    };
    std::vector<ObjectHandle> signalled;  // retreat signal 0x1b: raised on each fleet that leaves (0x2ba6c0)
    w.sim.set_retreat_hook([&signalled](ObjectHandle sender) { signalled.push_back(sender); });
    w.arrive_at_b();
    CHECK(w.cm->battle_active());
    if (got.forces.size() != 2 || got.forces[1].start.empty()) return;
    BattleResult res;
    res.winner = pEmpire;
    res.destroyed = {got.forces[1].start[0]};
    w.cm->finish_battle(res);
    const std::vector<uint32_t> f = w.sim.fleets_at(rB, pUnder);
    bool moving_to_c = false;
    std::vector<ObjectHandle> retreated;
    for (const FleetState& fl : w.sim.fleets())
        if (fl.alive && fl.owner == pUnder && fl.moving && fl.to == rA) {
            moving_to_c = true;
            retreated.push_back(fl.object);
        }
    CHECK(moving_to_c);
    CHECK(signalled == retreated);
    int retreat_events = 0;
    for (const GalacticEvent& e : w.sim.events()) retreat_events += e.kind == GalacticEventKind::BattleRetreat;
    CHECK(retreat_events == 0);  // R = -1: the loser's fleets retreat without a retreat event
}

// #1821 (0x3d5640 [H]): whichever own fleet is dropped on the planet, the troops of all of them take part, in orbit order:
// the marked lead (else the first company) on the map, the rest in reserve. After a loss those still in orbit stay aboard.
// A retreat (0x2ba850 [H]) brings the landed one back as a new fleet beside them. Nobody goes home.
void test_two_fleet_invasion(bool marked, bool retreat) {
    World w({{pEmpire, rB, tInfantry}, {pUnder, rB, tFrigate}, {pUnder, rB, tFrigate}, {pUnder, rB, tInfantry}, {pUnder, rB, tInfantry},
             {pUnder, rB, tInfantry}, {pUnder, rB, tInfantry}}, true);
    w.crules.types[tInfantry].hero = false;
    w.cm->config().human_choice = BattleChoice::Fight;
    BattleRequest got;
    w.cm->start_battle = [&](const BattleRequest& r) { return got = r, true; };
    const auto id = [&w](ObjectHandle h) { return static_cast<uint32_t>(w.store.id(h)); };
    const auto run = [&](const commands::EventData& ev) { return w.sim.execute(static_cast<uint8_t>(pUnder), ev); };
    CHECK(run(commands::fleet_management_event(commands::kFleetDetach, id(w.sim.planets()[rB].object), commands::kNoObject,
                                               id(w.sim.fleets()[w.fleet(rB, pUnder)].contents[1]))) == commands::RejectReason::None);
    const std::vector<uint32_t> fleets = w.sim.fleets_at(rB, pUnder);
    CHECK(fleets.size() == 2);
    if (fleets.size() != 2) return;
    std::vector<ObjectHandle> troops;
    for (const ObjectHandle h : w.sim.planets()[rB].surface)
        if (w.store.owner(h) == pUnder) troops.push_back(h);
    CHECK(troops.size() == 4);
    for (size_t i = 0; i < troops.size(); ++i)  // two companies aboard each fleet
        CHECK(run(commands::fleet_management_event(commands::kFleetLaunch, id(w.sim.fleets()[fleets[i / 2]].object), commands::kNoObject,
                                                   id(troops[i]))) == commands::RejectReason::None);
    const auto aboard = [&](uint32_t f, ObjectHandle h) { return w.sim.fleet_containing(h) == f && w.store.alive(h); };
    CHECK(aboard(fleets[0], troops[0]) && aboard(fleets[0], troops[1]) && aboard(fleets[1], troops[2]) && aboard(fleets[1], troops[3]));
    if (marked) CHECK(run(commands::ev::set_gui_index(id(troops[3]), commands::kPathfinderGuiIndex)) == commands::RejectReason::None);
    // the second fleet is dropped on the planet
    CHECK(run(commands::fleet_management_event(commands::kFleetLand, id(w.sim.planets()[rB].object), id(w.sim.fleets()[fleets[1]].object),
                                               commands::kNoObject)) == commands::RejectReason::None);
    for (int i = 0; i < 4 && !w.cm->battle_active(); ++i) w.sim.update();
    CHECK(w.cm->battle_active() && got.forces.size() == 2);
    if (got.forces.size() != 2 || got.forces[1].start.empty()) return;
    const ObjectHandle lead = troops[marked ? 3 : 0];
    std::erase(troops, lead);
    CHECK(got.forces[1].start == std::vector<ObjectHandle>{lead} && got.forces[1].reserve == troops);
    BattleResult res;
    res.winner = pEmpire;
    if (retreat) {
        res.landed = {lead};
        res.retreated = pUnder;
    } else {
        res.destroyed = {lead};
    }
    w.cm->finish_battle(res);
    w.sim.update();
    CHECK(w.store.alive(lead) == retreat && w.sim.planets()[rB].owner == pEmpire);
    CHECK(w.sim.fleets_at(rB, pUnder).size() == (retreat ? 3u : 2u));
    if (retreat) CHECK(w.sim.fleets()[w.sim.fleet_containing(lead)].contents == std::vector<ObjectHandle>{lead});
    CHECK(aboard(fleets[0], troops[0]) && aboard(fleets[marked ? 0 : 1], troops[1]) && aboard(fleets[1], troops[2]));
    for (const uint32_t f : fleets) CHECK(w.sim.fleets()[f].alive && !w.sim.fleets()[f].moving && w.sim.fleets()[f].planet == rB);
}

void test_pending_choice() {
    World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, true);
    w.cm->decide = [](const ConflictInfo&) { return BattleChoice::Pending; };
    w.arrive_at_b();
    CHECK(w.cm->state() == ConflictState::Vote && w.sim.paused());
    const int32_t frame = w.sim.frame();
    for (int i = 0; i < 10; ++i) w.sim.update();
    CHECK(w.sim.frame() == frame && w.cm->state() == ConflictState::Vote);  // galaxy frozen while deciding
    w.cm->choose(BattleChoice::AutoResolve);
    w.sim.update();  // Auto-Resolve = state 6 + force (GALACTIC_DIALOGS §1.5): set up and resolved in this tick
    CHECK(w.cm->log().size() == 1 && w.cm->log()[0].how == 1);
    CHECK(!w.sim.paused() && w.cm->state() == ConflictState::Idle && w.sim.frame() == frame);
    w.sim.update();
    CHECK(w.sim.frame() == frame + 1);
}

// #467: the profile's always-auto-resolve box sends the local player's conflict to auto-resolve without asking; the
// story lock keeps the prompt [port]; off, the prompt (decide) runs.
void test_always_auto_resolve() {
    for (const int mode : {0, 1, 2}) {  // 0 off, 1 on, 2 on + story-locked
        World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, true);
        int asked = 0;
        w.cm->decide = [&asked](const ConflictInfo&) {
            ++asked;
            return BattleChoice::Pending;
        };
        w.cm->config().always_auto_resolve = mode != 0;
        if (mode == 2) w.cm->story_lock = [](const ConflictInfo&) { return true; };
        w.arrive_at_b();
        if (mode == 1) {
            CHECK(asked == 0 && w.cm->log().size() == 1 && w.cm->log()[0].how == 1);
            CHECK(w.cm->state() == ConflictState::Idle);
        } else {
            CHECK(asked == 1 && w.cm->state() == ConflictState::Vote && w.cm->log().empty());
        }
    }
    std::printf("always auto-resolve: on -> resolved without asking; off or story-locked -> asked\n");
}

// L1/S4 integrator ask (3): GalacticSim::change_owner on a planet (GE 4.2 "clears the conflict") also drops the planet's
// queued conflict at the next service tail (logged, how 0); the active head stays.
void test_change_owner_drops_queued() {
    World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}, {pEmpire, rA, tFrigate}, {pUnder, rA, tFrigate}},
            true);
    w.cm->decide = [](const ConflictInfo&) { return BattleChoice::Pending; };
    w.arrive_at_b();
    CHECK(w.cm->state() == ConflictState::Vote && w.cm->space_queue().size() == 1);
    CHECK(w.cm->initiate_space_conflict(rA, pUnder));
    CHECK(w.cm->space_queue().size() == 2 && w.sim.planets()[rA].in_battle);
    const size_t logged = w.cm->log().size();
    CHECK(w.sim.change_owner(w.sim.planets()[rA].object, pUnder));
    CHECK(!w.sim.planets()[rA].in_battle && w.cm->space_queue().size() == 2);
    w.sim.update();  // paused (Vote): the service tail still runs
    CHECK(w.cm->space_queue().size() == 1 && w.cm->space_queue()[0].planet == rB && w.cm->state() == ConflictState::Vote);
    CHECK(w.cm->log().size() == logged + 1 && w.cm->log().back().planet == rA && w.cm->log().back().how == 0);
    CHECK(!w.sim.planets()[rA].in_battle && w.sim.planets()[rB].in_battle);
}

// #189 (docs/re/CHANGE_OWNER_EVACUATION.md): Change_Owner 0x3f7280. Old owner = the local player (the human Empire): every
// ground structure is removed, its orbit fleet gets the battle retreat's direct hop (0x2ba6c0: finder 0x2aa400 picks C, the
// planet with the Empire's barracks, over the nearer Underworld B) and its surface units retreat into a fleet (0x2ba850),
// which stays above A because that fleet makes the Empire A's orbit controller (finder 0x2a9dd0, no exclusion). Old owner
// = an AI (the Underworld at B): every object not the new owner's leaves, the hero by a respawn, the rest destroyed.
void test_change_owner_evacuates_local_player() {
    std::printf("  #189: Change_Owner evacuates the local player's planet; other owners lose their forces\n");
    World w({{pEmpire, rA, tBarracks}, {pEmpire, rA, tFrigate}, {pEmpire, rA, tInfantry}, {pEmpire, rC, tBarracks},
             {pUnder, rB, tBarracks}, {pUnder, rB, tFrigate}, {pUnder, rB, tCorvette}, {pUnder, rB, tInfantry}},
            true);
    w.rules.special.types.resize(tTypeCount);
    w.rules.special.types[tCorvette].named_hero = true;
    w.rules.special.default_hero_respawn_time = 40.0f;
    CHECK(w.sim.local_player() == pEmpire && w.sim.planets()[rA].owner == pEmpire && w.sim.planets()[rB].owner == pUnder);
    const uint32_t ef = w.fleet(rA, pEmpire);
    const std::vector<ObjectHandle> a_surface = w.sim.planets()[rA].surface;
    const std::vector<ObjectHandle> a_structures = w.sim.planets()[rA].structures;
    CHECK(ef != kNoFleet && a_surface.size() == 1 && a_structures.size() == 1);
    if (ef == kNoFleet || a_surface.size() != 1 || a_structures.size() != 1) return;
    const ObjectHandle infantry = a_surface[0];

    CHECK(w.sim.change_owner(w.sim.planets()[rA].object, pUnder));
    const PlanetState& a = w.sim.planets()[rA];
    CHECK(a.owner == pUnder && !w.store.alive(a_structures[0]) && a.structures.empty());
    const FleetState& fleet = w.sim.fleets()[ef];
    CHECK(fleet.alive && fleet.owner == pEmpire && fleet.moving && fleet.from == rA && fleet.to == rC);
    CHECK(a.surface.empty() && w.store.alive(infantry) && w.store.owner(infantry) == pEmpire);
    const uint32_t up = w.sim.fleet_containing(infantry);
    CHECK(up != kNoFleet && up != ef && w.sim.fleets()[up].planet == rA && !w.sim.fleets()[up].moving);

    std::vector<ObjectHandle> b_orbit, b_surface = w.sim.planets()[rB].surface, b_structures = w.sim.planets()[rB].structures;
    ObjectHandle hero{};
    for (uint32_t f : w.sim.fleets_at(rB, pUnder))
        for (ObjectHandle m : w.sim.fleets()[f].contents) {
            b_orbit.push_back(m);
            if (static_cast<uint32_t>(w.store.type(m)) == tCorvette) hero = m;
        }
    CHECK(b_orbit.size() == 2 && b_surface.size() == 1 && b_structures.size() == 1 && w.store.alive(hero));
    CHECK(w.sim.change_owner(w.sim.planets()[rB].object, pEmpire));
    const PlanetState& b = w.sim.planets()[rB];
    CHECK(b.owner == pEmpire && b.structures.empty() && b.surface.empty() && w.sim.fleets_at(rB, pUnder).empty());
    for (ObjectHandle h : b_orbit) CHECK(!w.store.alive(h));
    CHECK(!w.store.alive(b_surface.empty() ? ObjectHandle{} : b_surface[0]));
    CHECK(w.sim.respawns_pending(rB).size() == 1);  // the hero corvette: Default_Hero_Respawn_Time
}

// P4 sim: Set_Retreating (BT §4.6) during the pending choice and during a running auto-resolve.
void test_p4_set_retreating() {
    {
        World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, true);
        w.cm->decide = [](const ConflictInfo&) { return BattleChoice::Pending; };
        w.arrive_at_b();
        CHECK(w.cm->state() == ConflictState::Vote);
        CHECK(!w.cm->set_retreating(pEmpire));   // before Begin: refused (0x80670003)
        CHECK(!w.cm->set_retreating(pNeutral));  // not a side
        // SP Auto-Resolve is forced (GALACTIC_DIALOGS §1.5): resolved in the same tick, so no window for a
        // withdrawal (that is the MP "Always" dialog's Withdraw, §3.2, not modelled).
        w.cm->choose(BattleChoice::AutoResolve);
        w.sim.update();
        CHECK(w.cm->log().size() == 1 && w.cm->log()[0].how == 1 && w.cm->state() == ConflictState::Idle);
        CHECK(!w.cm->set_retreating(pUnder));  // nothing active
    }
    {
        World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, true);
        w.cm->decide = [](const ConflictInfo&) { return BattleChoice::Pending; };
        w.arrive_at_b();
        w.cm->choose(BattleChoice::Retreat);  // the pending dialog's Retreat (the human defender)
        w.sim.update();
        w.sim.update();
        CHECK(w.cm->log().size() == 1 && w.cm->log()[0].retreating == pEmpire && w.cm->log()[0].winner == pUnder);
    }
}

// #1777: the planet holds one list for both families. The map chooses which matching structures have markers.
void test_structure_handoff() {
    {
        World w(std::vector<StartingForce>(7, {pEmpire, rB, tBarracks}), true);
        CHECK(w.sim.ground_structure_count(rB) == 7 && w.sim.ground_base_level(rB) == 5);
    }
    for (bool space : {false, true}) {
        for (bool orbital : {false, true}) {
            std::vector<StartingForce> forces = {{pEmpire, rB, tBarracks}, {pEmpire, rB, tInfantry}};
            if (space) {
                forces.push_back({pEmpire, rB, tSB1});
                forces.push_back({pUnder, rC, tFrigate});
            } else {
                forces.push_back({pUnder, rB, tInfantry});
            }
            World w(std::move(forces), true);
            auto& type = w.rules.types[tBarracks];
            type.dummy = orbital ? kDummyOrbitalStructure : kDummyGroundStructure;
            type.ai_combat_power = 0.0f;
            BattleRequest got;
            w.cm->config().human_choice = BattleChoice::Fight;
            w.cm->start_battle = [&](const BattleRequest& r) {
                got = r;
                return true;
            };
            if (space) {
                w.arrive_at_b();
            } else {
                std::vector<ObjectHandle> invaders;
                for (auto h : w.sim.planets()[rB].surface)
                    if (w.store.owner(h) == pUnder) invaders.push_back(h);
                CHECK(w.sim.launch_units(pUnder, rB, invaders) == commands::RejectReason::None);
                CHECK(w.sim.invade(pUnder, rB, invaders) == commands::RejectReason::None);
                w.sim.update();
            }
            CHECK(w.cm->battle_active());
            const auto& planet = w.sim.planets()[rB];
            CHECK(planet.structures.size() == 1);
            CHECK(space == w.store.alive(got.starbase));
            CHECK(got.base_level == (space || !orbital ? 1 : 0));
            if (space == orbital) CHECK(got.structures == planet.structures);
            else CHECK(got.structures.empty());
            if (!space && orbital) {  // a surviving shipyard cannot defend the surface or keep the victors off it
                BattleResult result;
                result.winner = pUnder;
                result.destroyed = planet.surface;
                w.cm->finish_battle(result);
                w.sim.update();
                CHECK(!w.cm->battle_active() && w.cm->land_queue().empty());
                CHECK(planet.surface.size() == 1 && w.store.owner(planet.surface.front()) == pUnder);
                CHECK(planet.owner == pUnder && planet.structures.size() == 1);
            }
        }
    }
    // Linked missions can pit a different defender against the player. Plain maps have no planet snapshot.
    for (bool sandbox : {false, true}) {
        World w({{pEmpire, rB, tBarracks}, {pEmpire, rB, tSB1}, {pUnder, rB, tFrigate}}, true);
        w.rules.types[tBarracks].dummy = kDummyOrbitalStructure;
        BattleRequest got;
        w.cm->start_battle = [&](const BattleRequest& r) {
            got = r;
            return true;
        };
        ConflictManager::LinkedBattle b;
        b.kind = ConflictKind::Space;
        b.planet = rB;
        b.attacker = pEmpire;
        b.defender = pUnder;
        b.map = "M";
        b.sandbox = sandbox;
        CHECK(w.cm->start_linked(b) && w.cm->battle_active());
        CHECK(w.store.alive(got.starbase) == sandbox);
        CHECK(got.structures.size() == (sandbox ? 1u : 0u));
    }
}

// #1819: a shipyard above the planet is no ground force. It neither turns a landing into a battle nor falls with a lost one.
void test_orbital_structure_is_no_ground_base() {
    for (const bool barracks : {false, true}) {
        std::vector<StartingForce> forces = {{pEmpire, rB, tSB1}, {pUnder, rB, tInfantry}, {pUnder, rB, tInfantry}};
        if (barracks) forces.push_back({pEmpire, rB, tBarracks});
        World w(forces, false);
        // The World's type table has one structure type, so the shipyard borrows a ship type's slot after the start.
        w.rules.types[tUpgrade].kind = UnitKind::GroundStructure;
        w.rules.types[tUpgrade].dummy = kDummyOrbitalStructure;
        const ObjectHandle yard = w.sim.spawn_unit(pEmpire, rB, tUpgrade);
        CHECK(yard && w.sim.planets()[rB].structures.size() == (barracks ? 2u : 1u));
        CHECK(w.sim.ground_structure_count(rB) == (barracks ? 1 : 0));
        std::vector<ObjectHandle> troops;
        for (ObjectHandle h : w.sim.planets()[rB].surface)
            if (w.store.owner(h) == pUnder) troops.push_back(h);
        CHECK(w.sim.launch_units(pUnder, rB, troops) == commands::RejectReason::None);
        CHECK(w.sim.invade(pUnder, rB, troops) == commands::RejectReason::None);
        CHECK(w.cm->land_queue().size() == (barracks ? 1u : 0u));
        w.sim.update();
        CHECK(w.store.alive(yard) && w.sim.ground_structure_count(rB) == 0);  // the lost barracks took nothing else with it
        w.sim.update();  // the owner follows the landing
        CHECK(!w.sim.planets()[rB].surface.empty() && w.sim.planets()[rB].owner == pUnder);
    }
}

// #1492: TR stores secondary stations alongside surface buildings and zero-power orbital markers.
void test_orbital_auto_resolve() {
    auto run = [](uint8_t dummy, float power, int32_t expected_winner, int expected_rolls) {
        World w({{pEmpire, rB, tCorvette}, {pEmpire, rB, tBarracks}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, true);
        auto& structure = w.rules.types[tBarracks];
        structure.dummy = dummy;
        structure.ai_combat_power = power;
        w.cm->config().human_choice = BattleChoice::Fight;
        w.cm->start_battle = [](const BattleRequest&) { return true; };
        w.arrive_at_b();
        CHECK(w.cm->battle_active());
        int rolls = 0, losses = 0;
        w.cm->on_survival_roll = [&](int32_t owner, uint32_t type, bool) {
            if (owner == pEmpire && type == tBarracks) ++rolls;
        };
        const int32_t winner = w.cm->resolve_battle({}, [&](int32_t owner, uint32_t type) {
            if (owner == pEmpire && type == tBarracks) ++losses;
        });
        CHECK(winner == expected_winner);
        CHECK(rolls == expected_rolls);
        CHECK(losses == (winner == pUnder ? expected_rolls : 0));
        CHECK(w.sim.planets()[rB].structures.empty() == (losses == 1));
        return w.digest();
    };
    const auto first = run(kDummyOrbitalStructure, 200.0f, pUnder, 1);
    CHECK(first == run(kDummyOrbitalStructure, 200.0f, pUnder, 1));
    run(kDummyOrbitalStructure, 5000.0f, pEmpire, 1);
    run(kDummyGroundStructure, 5000.0f, pUnder, 0);
    run(kDummyOrbitalStructure, 0.0f, pUnder, 0);
}

// #2151 (0x60c710): the company a transport carries can decide a space battle. It counts for nothing when its transport has
// the higher power, and with the power of its first Unique_Space_Unit when a member has one.
void test_passengers_auto_resolve() {
    enum class Case { Company, StrongTransport, UniqueUnit };
    for (const auto kind : {Case::Company, Case::StrongTransport, Case::UniqueUnit}) {
        // Two corvettes (800) lose to the frigate (1000) by 0 to 400 without help.
        World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}, {pUnder, rC, tCorvette}, {pUnder, rC, tInfantry}}, false);
        w.rules.types[tInfantry].ai_combat_power = 700.0f;
        w.rules.types[tInfantry].company_transport = tUpgrade;
        w.rules.types[tUpgrade].ai_combat_power = kind == Case::StrongTransport ? 800.0f : 250.0f;
        if (kind == Case::UniqueUnit) {
            w.crules.types[tInfantry].members = {{tBarracks, 1}};  // 200, not enough on its own
            w.crules.types[tBarracks].unique_space_unit = tCorvette;
        }
        CHECK(w.sim.launch_units(pUnder, rC, w.sim.planets()[rC].surface) == commands::RejectReason::None);
        for (const uint32_t f : w.sim.fleets_at(rC, pUnder))
            CHECK(w.sim.move_fleet(pUnder, f, rB) == commands::RejectReason::None);
        for (int n = 0; n < 2000 && w.cm->log().empty(); ++n) w.sim.update();
        const auto& log = w.cm->log();
        CHECK(log.size() == 1 && log.front().winner == (kind == Case::StrongTransport ? pEmpire : pUnder));
        // Conflict save v8: the stand-ins of the last auto-resolve come back as they were written.
        ByteWriter galaxy, conflicts, again;
        w.sim.write(galaxy);
        w.cm->write(conflicts);
        World w2({{pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}, {pUnder, rC, tCorvette}, {pUnder, rC, tInfantry}}, false);
        w2.store = w.store;  // ObjectStore::read stand-in (test_save.cpp)
        w2.ids.set_next(w.ids.next());
        ByteReader galaxy_in(galaxy.bytes()), conflicts_in(conflicts.bytes());
        CHECK(w2.sim.read(galaxy_in) && w2.cm->read(conflicts_in));
        w2.cm->write(again);
        CHECK(again.bytes() == conflicts.bytes());
    }
}

// #2151: resolved from the map, the shipyard and the second station add no strength and take no roll (0x2ad100 lists the
// orbiting fleets, 0x608080 makes a planet its primary base only). A lost base takes both with it and all three count as
// losses (retail at Bakura: Golan-II, Golan-I, Heavy Frigate Shipyard). A base that holds keeps them.
void test_orbital_map_auto_resolve() {
    for (const bool strong_attack : {true, false}) {
        std::vector<StartingForce> forces{{pEmpire, rB, tSB1}, {pEmpire, rB, tBarracks}, {pEmpire, rB, tBarracks},
                                          {pUnder, rC, tCorvette}};
        if (strong_attack) forces.insert(forces.end(), 2, {pUnder, rC, tFrigate});
        else forces.insert(forces.end(), 4, {pEmpire, rB, tFrigate});
        World w(std::move(forces), false);
        auto& structure = w.rules.types[tBarracks];
        structure.dummy = kDummyOrbitalStructure;
        structure.ai_combat_power = 5000.0f;
        int rolls = 0;
        w.cm->on_survival_roll = [&](int32_t, uint32_t type, bool) { rolls += type == tBarracks; };
        w.arrive_at_b();
        const auto& log = w.cm->log();
        CHECK(log.size() == 1 && log.front().winner == (strong_attack ? pUnder : pEmpire));
        CHECK(rolls == 0);
        const auto& planet = w.sim.planets()[rB];
        CHECK(planet.structures.size() == (strong_attack ? 0u : 2u));
        CHECK(w.store.alive(planet.starbase) == !strong_attack);
        if (strong_attack) CHECK(!log.empty() && log.front().defender_losses == 3);
    }
}

// #2156 (0x60a140): the results screen's losses. A beaten side's base and stations are listed by type; a winner's base that
// falls is no loss (0x3fe750 removes it without a loss record). A battle between computer players lists nothing.
void test_auto_resolve_loss_list() {
    using Losses = std::vector<std::pair<int32_t, uint32_t>>;
    for (const bool human : {true, false}) {
        World w({{pEmpire, rB, tSB1}, {pEmpire, rB, tBarracks}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, human);
        w.cm->config().human_choice = BattleChoice::AutoResolve;
        w.rules.types[tBarracks].dummy = kDummyOrbitalStructure;
        w.crules.auto_resolve.winner_attrition = 0.0f;  // the attacker keeps its ships
        w.arrive_at_b();
        const auto& log = w.cm->log();
        CHECK(log.size() == 1 && log.front().defender_losses == 2 && log.front().attacker_losses == 0);
        CHECK(!log.empty() && log.front().losses == (human ? Losses{{pEmpire, tSB1}, {pEmpire, tBarracks}} : Losses{}));
    }
    {  // A base that holds is not listed.
        World w({{pEmpire, rB, tSB1}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}}, true);
        w.cm->config().human_choice = BattleChoice::AutoResolve;
        w.arrive_at_b();
        const auto& log = w.cm->log();
        CHECK(w.store.alive(w.sim.planets()[rB].starbase));
        CHECK(log.size() == 1 && log.front().losses == Losses(1, {pUnder, tCorvette}));
    }
    {  // A company lost with its transport is listed once, as the company.
        World w({{pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pUnder, rC, tCorvette}, {pUnder, rC, tInfantry}}, true);
        w.cm->config().human_choice = BattleChoice::AutoResolve;
        w.rules.types[tInfantry].company_transport = tUpgrade;
        CHECK(w.sim.launch_units(pUnder, rC, w.sim.planets()[rC].surface) == commands::RejectReason::None);
        for (const uint32_t f : w.sim.fleets_at(rC, pUnder)) CHECK(w.sim.move_fleet(pUnder, f, rB) == commands::RejectReason::None);
        for (int n = 0; n < 4000 && w.cm->log().empty(); ++n) w.sim.update();
        CHECK(w.cm->log().size() == 1 && w.cm->log().front().winner == pEmpire);
        if (w.cm->log().empty()) return;
        Losses under;
        for (const auto& loss : w.cm->log().front().losses)
            if (loss.first == pUnder) under.push_back(loss);
        std::ranges::sort(under);
        CHECK(under == (tCorvette < tInfantry ? Losses{{pUnder, tCorvette}, {pUnder, tInfantry}} : Losses{{pUnder, tInfantry}, {pUnder, tCorvette}}));
    }
    {  // The ground buildings that fall with an invaded planet are listed, once each although they fought.
        World w({{pEmpire, rB, tBarracks}, {pEmpire, rB, tBarracks}, {pUnder, rB, tInfantry}}, true);
        w.rules.types[tInfantry].ai_combat_power = 1000.0f;
        w.cm->config().human_choice = BattleChoice::AutoResolve;
        std::vector<ObjectHandle> mine;
        for (const ObjectHandle h : w.sim.planets()[rB].surface)
            if (w.store.owner(h) == pUnder) mine.push_back(h);
        CHECK(w.sim.launch_units(pUnder, rB, mine) == commands::RejectReason::None);
        CHECK(w.sim.invade(pUnder, rB, mine) == commands::RejectReason::None);
        for (int n = 0; n < 4000 && w.cm->log().empty(); ++n) w.sim.update();
        CHECK(w.cm->log().size() == 1 && w.cm->log().front().kind == ConflictKind::Land && w.cm->log().front().winner == pUnder);
        CHECK(!w.cm->log().empty() && w.cm->log().front().losses == Losses(2, {pEmpire, tBarracks}));
    }
    // The defender wins and keeps only its weakest unit, a frigate.
    World w({{pEmpire, rB, tSB1}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}}, true);
    w.cm->config().human_choice = BattleChoice::AutoResolve;
    w.crules.auto_resolve.attrition_allowance = 10.0f;
    w.rules.types[tSB1].ai_combat_power = 1500.0f;
    w.arrive_at_b();
    const auto& log = w.cm->log();
    CHECK(log.size() == 1 && log.front().winner == pEmpire);
    CHECK(!w.store.alive(w.sim.planets()[rB].starbase));
    CHECK(!log.empty() && log.front().defender_losses == 1 && (log.front().losses == Losses{{pEmpire, tFrigate}, {pUnder, tFrigate}}));
}

// P4 sim: a running tactical battle resolved by auto-resolve (BT §4.5): deaths so far removed, forced, from tactical.
void test_p4_resolve_battle() {
    World w({{pEmpire, rA, tFrigate}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tCorvette}, {pUnder, rC, tFrigate}}, true);
    w.cm->config().human_choice = BattleChoice::Fight;
    BattleRequest got;
    w.cm->start_battle = [&](const BattleRequest& r) {
        got = r;
        return true;
    };
    BattleResult none;
    CHECK(w.cm->resolve_battle(none) == kNoPlayer);  // no battle
    w.arrive_at_b();
    CHECK(w.cm->battle_active());
    if (got.forces.size() != 2 || got.forces[0].start.size() < 2) return;
    BattleResult so_far;
    so_far.destroyed = {got.forces[0].start[1]};  // the defender's corvette died in the battle
    w.sim.set_emit_events(true);
    // #1492: zero budgets force the losing frigate to die. The winner keeps its weakest unit.
    w.crules.auto_resolve.tactical_multiplier = 0.0f;
    std::vector<std::pair<int32_t, uint32_t>> reported;
    const int32_t winner = w.cm->resolve_battle(so_far, [&](int32_t owner, uint32_t type) { reported.emplace_back(owner, type); });
    CHECK(reported.size() == 1 && reported[0].second == tFrigate && reported[0].first == (winner == pEmpire ? pUnder : pEmpire));
    // ref5 t02 (battle_loss): the tactical Auto-resolve button decides in tactical mode, so every loss, the battle's own and
    // the roll's, takes the "hero defeated" path (ObjectDestroyed value 0: STORY_DEFEAT_HERO stays), never the galactic
    // auto-resolve's (value 1).
    size_t losses = 0;
    for (const GalacticEvent& e : w.sim.events())
        if (e.kind == GalacticEventKind::ObjectDestroyed) {
            ++losses;
            CHECK(e.value == 0);
        }
    CHECK(losses >= 1);
    CHECK(winner == pEmpire || winner == pUnder);
    CHECK(!w.store.alive(got.forces[0].start[1]) && !w.cm->battle_active() && w.cm->space_queue().empty());
    CHECK(w.cm->log().size() == 1 && w.cm->log()[0].how == 1 && w.cm->log()[0].winner == winner);
    CHECK(!w.sim.planets()[rB].in_battle && !w.sim.paused());
    // Deterministic: the same flow again gives the same digest.
    World v({{pEmpire, rA, tFrigate}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tCorvette}, {pUnder, rC, tFrigate}}, true);
    v.cm->config().human_choice = BattleChoice::Fight;
    BattleRequest got2;
    v.cm->start_battle = [&](const BattleRequest& r) {
        got2 = r;
        return true;
    };
    v.arrive_at_b();
    BattleResult so_far2;
    if (got2.forces.size() == 2 && got2.forces[0].start.size() >= 2) so_far2.destroyed = {got2.forces[0].start[1]};
    v.sim.set_emit_events(true);
    v.crules.auto_resolve.tactical_multiplier = 0.0f;
    CHECK(v.cm->resolve_battle(so_far2) == winner && v.digest() == w.digest());

    // Inside a battle the base is a unit on the map, not the planet: it is a loss for the winner too (0x60a140; #2156).
    World b({{pEmpire, rB, tSB1}, {pEmpire, rB, tFrigate}, {pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}}, true);
    b.cm->config().human_choice = BattleChoice::Fight;
    b.cm->start_battle = [](const BattleRequest&) { return true; };
    b.rules.types[tSB1].ai_combat_power = 1500.0f;
    b.crules.auto_resolve.tactical_multiplier = 0.0f;  // the winner keeps its weakest unit, a frigate
    b.arrive_at_b();
    reported.clear();
    CHECK(b.cm->resolve_battle(none, [&](int32_t owner, uint32_t type) { reported.emplace_back(owner, type); }) == pEmpire);
    CHECK(std::count(reported.begin(), reported.end(), std::pair{pEmpire, static_cast<uint32_t>(tSB1)}) == 1);
}

// #2528: reserves belong to the invasion record too. A victory should leave excess companies in orbit.
void test_invasion_survivor_limit() {
    for (bool tactical : {false, true}) {
        // Vary both the cap and the number of slots occupied before the battle.
        for (const auto& [limit, present] : {std::pair{10, 0}, std::pair{5, 1}, std::pair{1, 1}, std::pair{0, 0}}) {
            std::vector<StartingForce> forces{{pEmpire, rB, tBarracks}};
            for (int i = 0; i < 11; ++i) forces.push_back({pUnder, rB, tInfantry});
            World w(forces, tactical);
            w.rules.constants.max_ground_forces_on_planet = limit;
            w.rules.types[tInfantry].ai_combat_power = 1000.0f;
            auto& sim = w.sim;
            const auto& planet = sim.planets()[rB];
            std::vector<ObjectHandle> troops = planet.surface;
            CHECK(troops.size() == 11);
            if (present) troops.pop_back();
            const int32_t slots = limit - present;
            CHECK(sim.launch_units(pUnder, rB, troops) == commands::RejectReason::None);
            w.cm->config().human_choice = BattleChoice::Fight;
            w.cm->start_battle = [](const BattleRequest&) { return true; };
            CHECK(sim.invade(pUnder, rB, troops) == commands::RejectReason::None);
            CHECK(w.cm->land_queue().size() == 1);
            const auto invaders = w.cm->land_queue().front().units;
            CHECK(invaders.size() == troops.size());
            sim.update();
            if (tactical) {
                CHECK(w.cm->battle_active());
                BattleResult result;
                result.winner = pUnder;
                result.destroyed = planet.structures;
                result.landed = {invaders.front()};
                w.cm->finish_battle(result);
            }
            CHECK(w.cm->log().size() == 1 && w.cm->log().front().winner == pUnder);
            CHECK(sim.surface_forces(rB) == limit);
            int32_t landed = 0;
            for (const auto& event : sim.events())
                if (event.kind == GalacticEventKind::UnitsLanded && event.planet == rB && event.player == pUnder)
                    landed += event.value;
            CHECK(landed == slots);
            for (size_t i = 0; i < invaders.size(); ++i) {
                const ObjectHandle unit = invaders[i];
                CHECK(w.store.alive(unit) && w.store.owner(unit) == pUnder);
                const bool on_ground = i < static_cast<size_t>(slots);
                CHECK(std::count(planet.surface.begin(), planet.surface.end(), unit) == (on_ground ? 1 : 0));
                int in_orbit = 0;
                for (uint32_t f : sim.fleets_at(rB, pUnder)) {
                    const auto& members = sim.fleets()[f].contents;
                    if (std::find(members.begin(), members.end(), unit) != members.end()) ++in_orbit;
                }
                CHECK(in_orbit == (on_ground ? 0 : 1));
            }
            sim.update();
            if (limit > 0) CHECK(planet.owner == pUnder);
        }
    }
}

void test_land_invasion() {
    World w({{pEmpire, rB, tInfantry}, {pUnder, rB, tFrigate}, {pUnder, rB, tInfantry}, {pUnder, rB, tInfantry},
             {pUnder, rB, tInfantry}},
            false);
    // The Underworld infantry spawned in orbit (StartingForce ground units at a planet held by... check).
    const std::vector<uint32_t> uf = w.sim.fleets_at(rB, pUnder);
    std::vector<objects::ObjectHandle> invaders;
    for (uint32_t f : uf)
        for (objects::ObjectHandle h : w.sim.fleets()[f].contents)
            if (w.rules.types[w.store.type(h)].kind == UnitKind::GroundUnit) invaders.push_back(h);
    if (invaders.empty()) {
        // Starting ground forces land on the surface: move them up into orbit first.
        std::vector<objects::ObjectHandle> mine;
        for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
            if (w.store.owner(h) == pUnder) mine.push_back(h);
        CHECK(w.sim.launch_units(pUnder, rB, mine) == commands::RejectReason::None);
        invaders = mine;
    }
    CHECK(invaders.size() == 3);
    // There is also an orbit conflict at B (Underworld frigate vs nothing in orbit: no defender fleet).
    w.sim.set_emit_events(true);
    CHECK(w.sim.invade(pUnder, rB, invaders) == commands::RejectReason::None);
    CHECK(w.cm->land_queue().size() == 1);
    // #999 (Land_Invade 0x2b0520): a defended invasion raises one LandInvade (the invasion announcer) and no landing.
    size_t invades = 0, landed = 0;
    for (const GalacticEvent& e : w.sim.events()) {
        if (e.kind == GalacticEventKind::LandInvade && e.player == pUnder && e.planet == rB) ++invades;
        if (e.kind == GalacticEventKind::UnitsLanded) ++landed;
    }
    CHECK(invades == 1 && landed == 0);
    w.sim.set_emit_events(false);
    w.sim.update();
    CHECK(w.cm->land_queue().empty());
    CHECK(w.cm->log().size() == 1 && w.cm->log()[0].kind == ConflictKind::Land && w.cm->log()[0].how == 1);
    if (!w.cm->log().empty() && w.cm->log()[0].winner == pUnder) {
        // The attacker's survivors landed: no Empire unit left on the surface, Underworld units there.
        bool under = false, emp = false;
        for (objects::ObjectHandle h : w.sim.planets()[rB].surface) {
            if (!w.store.alive(h)) continue;
            under = under || w.store.owner(h) == pUnder;
            emp = emp || w.store.owner(h) == pEmpire;
        }
        CHECK(under && !emp);
    }
    std::printf("land invasion: %s\n", w.cm->log().empty() ? "-" : w.cm->log()[0].text(w.sim).c_str());
}

// #558 (docs/re/AUTORESOLVE_FIRE_AND_HANGARS.md, 0x608080 / 0x60b0d0 / 0x60d2a0 / 0x60a140 [H]): on land the defender's
// planet is one combatant fighting with its persisted built objects (the first fires); it dies with its side, is kept
// when its side wins, is never the weakest and is no loss record. #2157: its ground structures fight beside it, each a
// combatant that can be lost in a won battle, and the ones left fall with it.
void test_land_planet_combatant() {
    std::printf("  #558: land auto-resolve, the planet combatant and its structures\n");
    const GalacticRules gr = make_rules();
    const ConflictRules cr = make_conflict_rules();
    const ArCombatant pl = make_ar_planet(gr, cr, pEmpire, {tFrigate, tInfantry});
    CHECK(pl.planet && pl.owner == pEmpire && pl.pieces.size() == 2 && pl.spawned.empty());
    CHECK(pl.pieces.size() == 2 && pl.pieces[0].type == tFrigate && pl.pieces[0].power == gr.types[tFrigate].ai_combat_power &&
          pl.pieces[0].categories == kCatCapital && pl.pieces[1].type == tInfantry && pl.shot.type == tFrigate);
    CHECK(make_ar_planet(gr, cr, pEmpire, {}).pieces.empty());

    const ContrastTable ct = make_contrast();
    const AutoResolveConstants k;
    ArCombatant planet;
    planet.owner = 0;
    planet.planet = true;
    {  // the defender loses: its empty planet fires nothing, dies, and is no loss record
        AutoResolveInput in;
        in.space = false;
        in.attacker = 1;
        in.combatants = {planet, unit(1, 1000.0f, kCatInfantry)};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng(5u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.winner == 1 && r.rem[1] == r.vec[1] && r.survives[0] == 0 && r.losses[0] == 0);
    }
    {  // the planet is in the survival pick: one draw more than the same battle without it
        AutoResolveInput in;
        in.space = false;
        in.attacker = 1;
        in.combatants = {unit(0, 100.0f, kCatInfantry), unit(1, 1000.0f, kCatInfantry)};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng_a(9u), rng_b(9u);
        const AutoResolveResult without = auto_resolve(in, ct, k, rng_a);
        in.combatants.insert(in.combatants.begin(), planet);
        const AutoResolveResult with = auto_resolve(in, ct, k, rng_b);
        CHECK(with.draws == without.draws + 1 && with.winner == without.winner);
        std::printf("    survival draws: %u without the planet, %u with it\n", without.draws, with.draws);
    }
    {  // the defender wins: the planet is kept with no budget test, and it is not the weakest (the unit dies)
        AutoResolveInput in;
        in.space = false;
        in.attacker = 1;
        in.combatants = {planet, unit(0, 1000.0f, kCatInfantry), unit(1, 100.0f, kCatInfantry)};
        in.players = {{0, true, true}, {1, true, true}};
        in.from_tactical = true;
        AutoResolveConstants none = k;
        none.tactical_multiplier = 0.0f;  // a zero budget: nothing can pay
        SimRng rng(5u);
        const AutoResolveResult r = auto_resolve(in, ct, none, rng);
        CHECK(r.winner == 0 && r.budget[0] == 0.0 && r.survives[0] == 1 && r.survives[1] == 0 && r.losses[0] == 1);
        std::printf("    defender wins, budget %.0f: planet kept %d, unit kept %d\n", r.budget[0], r.survives[0], r.survives[1]);
    }
    {  // built objects: both P in the vector, the first one fires once
        AutoResolveInput in;
        in.space = false;
        in.attacker = 1;
        ArCombatant built = planet;
        ArPiece a, b;
        a.categories = b.categories = kCatCapital;
        a.power = 500.0f;
        b.power = 300.0f;
        built.pieces = {a, b};
        built.shot = a;
        in.combatants = {built, unit(1, 2000.0f, kCatCapital)};
        in.players = {{0, true, true}, {1, true, true}};
        SimRng rng(7u);
        const AutoResolveResult r = auto_resolve(in, ct, k, rng);
        CHECK(r.vec[0][3] == 800.0 && r.rem[1][3] == 1500.0);
    }

    // The conflict manager: an Underworld invasion of the Empire's B with one infantry. Two barracks hold it alone, unless
    // they have no combatant interface. At an allowance of 10 the winner can pay for neither: both die in the roll, and
    // the attacker collects their bounty (the winning side's planet counts as its survivor, 0x60a140, so no weakest is kept).
    // The loser's, cleared with the planet, pay nothing.
    for (const auto [defended, allowance] : {std::pair{false, 1.0f}, std::pair{true, 1.0f}, std::pair{true, 10.0f}}) {
        const bool wiped = allowance > 1.0f;
        World w({{pEmpire, rB, tBarracks}, {pEmpire, rB, tBarracks}, {pUnder, rB, tInfantry}}, false);
        w.crules.types[tBarracks].combatant = defended;
        w.rules.factions[1].benefits_from_corruption = true;  // the Underworld
        w.crules.types[tBarracks].bounty = 30;
        w.crules.auto_resolve.attrition_allowance = allowance;
        w.sim.set_corruption(rB, kCorruptionRacketeering, pUnder);
        int rolls = 0;
        w.cm->on_survival_roll = [&](int32_t owner, uint32_t type, bool) { rolls += owner == pEmpire && type == tBarracks; };
        CHECK(w.sim.planets()[rB].owner == pEmpire);
        std::vector<objects::ObjectHandle> mine, barracks;
        for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
            if (w.store.owner(h) == pUnder) mine.push_back(h);
        barracks = w.sim.planets()[rB].structures;
        CHECK(barracks.size() == 2);
        CHECK(w.sim.launch_units(pUnder, rB, mine) == commands::RejectReason::None);
        CHECK(w.sim.invade(pUnder, rB, mine) == commands::RejectReason::None);
        w.sim.update();
        CHECK(w.cm->log().size() == 1);
        if (w.cm->log().size() != 1 || barracks.size() != 2) continue;
        const ConflictLogEntry& e = w.cm->log()[0];
        CHECK(e.kind == ConflictKind::Land && e.how == 1 && e.winner == (defended ? pEmpire : pUnder));
        CHECK(rolls == (defended ? 2 : 0));
        const auto standing = std::count_if(barracks.begin(), barracks.end(), [&](ObjectHandle b) { return w.store.alive(b); });
        CHECK(standing + e.defender_losses == 2 && (standing == 0) == (wiped || !defended));
        CHECK(e.attacker_bounty == (defended ? 30 * e.defender_losses : 0));
        if (!defended) {
            bool landed = false;
            for (objects::ObjectHandle h : w.sim.planets()[rB].surface) landed = landed || (w.store.alive(h) && w.store.owner(h) == pUnder);
            CHECK(landed);
        }
        std::printf("    %s: %s, barracks %s\n", wiped ? "barracks fight and die" : defended ? "barracks fight" : "no combatants", e.text(w.sim).c_str(),
                    w.store.alive(barracks[0]) ? "kept" : "cleared");
    }
}

// #1821 (0x3d5640 [H]): what the player's drop of a fleet on a planet's ground forces does on a surface that is not its own.
// A defended one is invaded by the ground units of every own fleet in that orbit; an undefended one takes the dropped fleet's
// units up to Max_Ground_Forces_On_Planet. Nothing is lost or doubled either way.
void test_fleet_land_on_foreign_surface() {
    using commands::RejectReason;
    const auto id = [](const World& w, ObjectHandle h) { return static_cast<uint32_t>(w.store.id(h)); };
    const auto land = [&](World& w, PlanetIndex p, uint32_t fleet, uint32_t unit = commands::kNoObject) {
        return w.sim.execute(pUnder, commands::fleet_management_event(commands::kFleetLand, id(w, w.sim.planets()[p].object),
                                                                     id(w, w.sim.fleets()[fleet].object), unit));
    };
    // The Underworld's infantry at B, lifted into its orbit fleet there; the last one split off into a second fleet.
    const auto lift = [&](World& w, std::vector<ObjectHandle>& troops) {
        for (ObjectHandle h : w.sim.planets()[rB].surface)
            if (w.store.owner(h) == pUnder) troops.push_back(h);
        CHECK(w.sim.launch_units(pUnder, rB, troops) == RejectReason::None);
        CHECK(w.sim.execute(pUnder, commands::fleet_management_event(commands::kFleetDetach, id(w, w.sim.planets()[rB].object),
                                                                    commands::kNoObject, id(w, troops.back()))) == RejectReason::None);
        CHECK(w.sim.fleets_at(rB, pUnder).size() == 2);
    };
    // How often a unit is held by a fleet or a surface: always once.
    const auto places = [](const World& w, ObjectHandle h) {
        size_t n = 0;
        for (const FleetState& f : w.sim.fleets())
            if (f.alive) n += static_cast<size_t>(std::count(f.contents.begin(), f.contents.end(), h));
        for (const PlanetState& p : w.sim.planets()) n += static_cast<size_t>(std::count(p.surface.begin(), p.surface.end(), h));
        return n;
    };
    const std::vector<StartingForce> attackers = {{pUnder, rB, tFrigate}, {pUnder, rB, tInfantry}, {pUnder, rB, tInfantry}, {pUnder, rB, tInfantry}};
    // Defended by a unit, by a ground building only.
    for (const uint32_t defender : {uint32_t{tInfantry}, uint32_t{tBarracks}}) {
        std::vector<StartingForce> forces = {{pEmpire, rB, defender}};
        forces.insert(forces.end(), attackers.begin(), attackers.end());
        World w(forces, false);
        w.rules.types[tBarracks].dummy = kDummyGroundStructure;
        std::vector<ObjectHandle> troops;
        lift(w, troops);
        const uint32_t main_fleet = w.sim.fleet_containing(troops[0]);
        CHECK(land(w, rB, main_fleet, id(w, w.sim.fleets()[main_fleet].contents[0])) == RejectReason::InvalidUnit);  // the frigate
        CHECK(w.cm->land_queue().empty());
        CHECK(land(w, rB, main_fleet) == RejectReason::None);
        CHECK(w.cm->land_queue().size() == 1);
        if (w.cm->land_queue().size() != 1) continue;
        const ConflictInfo& c = w.cm->land_queue()[0];
        CHECK(c.attacker == pUnder && c.defender == pEmpire && c.planet == rB && c.units.size() == 3);
        for (ObjectHandle h : troops) CHECK(std::count(c.units.begin(), c.units.end(), h) == 1 && places(w, h) == 1);
        // A second order while that invasion is queued (the next unit of a Ctrl stack): refused, nobody moves.
        const uint64_t before = w.digest();
        CHECK(land(w, rB, main_fleet) == RejectReason::NotAllowed);
        CHECK(land(w, rB, w.sim.fleet_containing(troops[2]), id(w, troops[2])) == RejectReason::NotAllowed);
        CHECK(w.cm->land_queue().size() == 1 && w.digest() == before);
    }
    {  // One unit dropped: it invades alone. A type the planet restricts stays out.
        std::vector<StartingForce> forces = {{pEmpire, rB, tInfantry}};
        forces.insert(forces.end(), attackers.begin(), attackers.end());
        World w(forces, false);
        std::vector<ObjectHandle> troops;
        lift(w, troops);
        w.rules.types[tPlanetB].restricted_types = {tInfantry};
        const uint32_t f = w.sim.fleet_containing(troops[0]);
        CHECK(land(w, rB, f) == RejectReason::InvalidUnit && w.cm->land_queue().empty());
        w.rules.types[tPlanetB].restricted_types.clear();
        CHECK(land(w, rB, f, 999999u) == RejectReason::InvalidUnit && w.cm->land_queue().empty());  // a dead unit is not "all"
        w.sim.push_pause();  // a battle is pending
        CHECK(land(w, rB, f, id(w, troops[1])) == RejectReason::NotAllowed && w.cm->land_queue().empty());
        w.sim.pop_pause();
        CHECK(land(w, rB, f, id(w, troops[1])) == RejectReason::None && w.cm->land_queue().size() == 1);
        if (!w.cm->land_queue().empty()) CHECK(w.cm->land_queue()[0].units == std::vector<ObjectHandle>{troops[1]});
    }
    {  // Undefended: the dropped fleet's units land, as many as the surface takes; the other fleet stays in orbit.
        std::vector<StartingForce> forces = attackers;
        forces.push_back({pUnder, rB, tInfantry});
        forces.push_back({pEmpire, rB, tSB1});  // the Empire holds the planet from orbit only
        World w(forces, false);
        std::vector<ObjectHandle> troops;
        lift(w, troops);
        w.sim.update();
        CHECK(troops.size() == 4 && w.sim.planets()[rB].surface.empty() && w.sim.planets()[rB].owner != pUnder);
        w.rules.constants.max_ground_forces_on_planet = 2;
        const uint32_t f = w.sim.fleet_containing(troops[0]);
        CHECK(land(w, rB, f) == RejectReason::None && w.cm->land_queue().empty());
        CHECK(w.sim.planets()[rB].surface == std::vector<ObjectHandle>({troops[0], troops[1]}));
        for (ObjectHandle h : troops) CHECK(places(w, h) == 1);
        CHECK(land(w, rB, w.sim.fleet_containing(troops[3])) == RejectReason::NotAllowed);  // full
        w.sim.update();
        CHECK(w.sim.planets()[rB].owner == pUnder);
    }
    {  // An ally's surface takes the landing and never turns it into a battle (0x3d5640's allied branch).
        std::vector<StartingForce> forces = {{pEmpire, rB, tInfantry}};
        forces.insert(forces.end(), attackers.begin(), attackers.end());
        World w(forces, false);
        std::vector<ObjectHandle> troops;
        lift(w, troops);
        w.sim.set_relation(pEmpire, pUnder, Relation::Ally);
        CHECK(land(w, rB, w.sim.fleet_containing(troops[0])) == RejectReason::None && w.cm->land_queue().empty());
        CHECK(w.sim.planets()[rB].surface.size() == 3 && w.sim.planets()[rB].owner == pEmpire);
        for (ObjectHandle h : troops) CHECK(places(w, h) == 1);
    }
}

// #1822 (0x3d51f0 [H]): an order that names neither a unit nor a fleet lifts the player's whole garrison.
void test_garrison_lift() {
    using commands::RejectReason;
    constexpr uint32_t kNone = commands::kNoObject;
    const std::vector<StartingForce> forces = {{pUnder, rA, tFrigate}, {pUnder, rA, tInfantry}, {pUnder, rA, tInfantry},
                                               {pUnder, rA, tInfantry}, {pUnder, rB, tFrigate}, {pEmpire, rC, tInfantry}};
    const auto id = [](const World& w, ObjectHandle h) { return static_cast<uint32_t>(w.store.id(h)); };
    const auto planet = [&](const World& w, PlanetIndex p) { return id(w, w.sim.planets()[p].object); };
    const auto holds = [](const World& w, uint32_t f, const std::vector<ObjectHandle>& units) {
        return f != kNoFleet && std::all_of(units.begin(), units.end(), [&](ObjectHandle h) { return w.sim.fleet_containing(h) == f; });
    };
    for (const bool join : {true, false}) {  // into the fleet in orbit; into a new fleet in slot 2
        World w(forces, false);
        const std::vector<ObjectHandle> troops = w.sim.planets()[rA].surface;
        const uint32_t orbit = w.fleet(rA, pUnder);
        CHECK(troops.size() == 3 && orbit != kNoFleet);
        const auto order = join ? commands::fleet_management_event(commands::kFleetLaunch, id(w, w.sim.fleets()[orbit].object), kNone, kNone)
                                : commands::fleet_management_event(commands::kFleetMoveNew, planet(w, rA), kNone, kNone, planet(w, rA)).set("b", 2u);
        CHECK(w.sim.execute(pUnder, order) == RejectReason::None && w.sim.planets()[rA].surface.empty());
        const uint32_t f = w.sim.fleet_containing(troops[0]);
        CHECK(holds(w, f, troops) && (f == orbit) == join && w.sim.fleets()[f].contents.size() == (join ? 4u : 3u));
        if (!join) CHECK(w.sim.fleets()[f].slot == 2);
        CHECK(w.sim.execute(pUnder, order) == RejectReason::InvalidUnit);  // nobody left below
    }
    {  // to another planet, for slot 1 there
        World w(forces, false);
        const std::vector<ObjectHandle> troops = w.sim.planets()[rA].surface;
        CHECK(w.sim.execute(pUnder, commands::fleet_management_event(commands::kFleetMoveNew, planet(w, rA), kNone, kNone, planet(w, rB)).set("b", 1u)) ==
              RejectReason::None);
        const uint32_t f = w.sim.fleet_containing(troops[0]);
        CHECK(holds(w, f, troops) && w.sim.fleets()[f].moving);
        for (int i = 0; i < 2000 && w.sim.fleets()[f].moving; ++i) w.sim.update();
        CHECK(holds(w, f, troops) && w.sim.fleets()[f].planet == rB && w.sim.fleets()[f].slot == 1);
    }
    {  // refused with nobody moved: a planet out of reach, a stale unit id, the story's combine lock on the human
        World w(make_setup(forces, false, false));
        const uint64_t before = w.digest();
        CHECK(w.sim.execute(pUnder, commands::fleet_management_event(commands::kFleetMoveNew, planet(w, rA), kNone, kNone, planet(w, rC))) !=
              RejectReason::None);
        CHECK(w.sim.execute(pUnder, commands::fleet_management_event(commands::kFleetMoveNew, planet(w, rA), kNone, 999999u, planet(w, rA))) ==
              RejectReason::InvalidUnit);
        CHECK(w.digest() == before && w.sim.planets()[rA].surface.size() == 3);
        World h({{pEmpire, rA, tFrigate}, {pEmpire, rA, tInfantry}, {pUnder, rC, tInfantry}}, true);
        StoryGates gates;
        gates.fleet_combine = false;
        h.sim.set_story_gates(gates);
        CHECK(h.sim.execute(pEmpire, commands::fleet_management_event(commands::kFleetLaunch, id(h, h.sim.fleets()[h.fleet(rA, pEmpire)].object), kNone, kNone)) ==
              RejectReason::NotAllowed);
        CHECK(h.sim.planets()[rA].surface.size() == 1);
    }
}

// a1h t03 (A1_READINGS §31.2): the Invade event executor 0x48ff50 drops the event while the galactic pause counter is
// raised, or while a story-linked battle is pending and the local player is attacker or defender of a queued conflict
// (0x2b0350). GalacticTaskForce.Invade 0x6ce600 calls Land_Invade (GalacticSim::invade) directly: no gate.
void test_invade_event_gates() {
    World w({{pEmpire, rA, tInfantry}, {pEmpire, rB, tInfantry}, {pUnder, rA, tFrigate}, {pUnder, rA, tInfantry},
             {pUnder, rB, tFrigate}, {pUnder, rB, tInfantry}, {pUnder, rB, tInfantry}},
            true);  // the Empire is the human (local) player
    CHECK(w.sim.local_player() == pEmpire);
    auto launch = [&w](PlanetIndex p) {
        std::vector<objects::ObjectHandle> mine;
        for (objects::ObjectHandle h : w.sim.planets()[p].surface)
            if (w.store.owner(h) == pUnder) mine.push_back(h);
        CHECK(w.sim.launch_units(pUnder, p, mine) == commands::RejectReason::None);
        return mine;
    };
    const std::vector<objects::ObjectHandle> at_a = launch(rA), at_b = launch(rB);
    CHECK(at_a.size() == 1 && at_b.size() == 2);
    auto event = [&w](PlanetIndex p, std::span<const objects::ObjectHandle> units) {
        commands::EventData ev(commands::EventType::Invade);
        ev.set("planet", static_cast<uint32_t>(w.store.id(w.sim.planets()[p].object)));
        std::vector<uint32_t> ids;
        for (objects::ObjectHandle h : units) ids.push_back(static_cast<uint32_t>(w.store.id(h)));
        ev.set_ids("units", std::move(ids));
        return ev;
    };
    const std::span<const objects::ObjectHandle> b0(at_b.data(), 1), b1(at_b.data() + 1, 1);
    // The pause counter is raised: dropped.
    w.sim.push_pause();
    CHECK(w.sim.execute(pUnder, event(rB, b0)) == commands::RejectReason::NotAllowed && w.cm->land_queue().empty());
    w.sim.pop_pause();
    // A linked battle is pending but the local player is in no queued conflict: the event runs.
    CHECK(w.sim.queue_linked_battle() && !w.cm->in_queued_conflict(pEmpire));
    CHECK(w.sim.execute(pUnder, event(rB, b0)) == commands::RejectReason::None && w.cm->land_queue().size() == 1);
    CHECK(w.cm->in_queued_conflict(pEmpire) && w.cm->in_queued_conflict(pUnder) && !w.cm->in_queued_conflict(pNeutral));
    // Now the local player (defender at B) is in a queued conflict: dropped.
    CHECK(w.sim.execute(pUnder, event(rB, b1)) == commands::RejectReason::NotAllowed && w.cm->land_queue().size() == 1);
    // The AI task-force path (Land_Invade directly) is not gated.
    CHECK(w.sim.invade(pUnder, rA, at_a) == commands::RejectReason::None && w.cm->land_queue().size() == 2);
    w.sim.clear_linked_battle();
    // Only the issuer's own units land: the Empire cannot invade with Underworld units.
    CHECK(w.sim.execute(pEmpire, event(rB, b1)) == commands::RejectReason::NotOwner);
    std::printf("invade event gates: pause and linked-battle gates on the event, none on the AI's direct call\n");
}

// a1i t03 (A1_READINGS §31.7, REMAINING_GAPS 6.4): the story block (linked battle pending + the LOCAL player in a queued
// conflict, 0x2b0350) gates the paused query 0x4b2360 and the FleetManagement 0x5af260, MoveThroughObjects 0x3c4460 and
// SpecialAbility 0x4b4d70 executors. It never looks at the issuer: an AI player's commands run while the local player
// is in no queued conflict, and are dropped once it is. MoveObjectToObject 0x3af410 has no gate.
void test_linked_battle_gates() {
    World w({{pEmpire, rA, tInfantry}, {pEmpire, rB, tInfantry}, {pUnder, rB, tFrigate}, {pUnder, rB, tInfantry},
             {pUnder, rC, tFrigate}, {pUnder, rC, tInfantry}, {pUnder, rC, tInfantry}},
            true);  // the Empire is the human (local) player; the Underworld is an AI player
    CHECK(w.sim.local_player() == pEmpire);
    const auto id = [&w](objects::ObjectHandle h) { return static_cast<uint32_t>(w.store.id(h)); };
    std::vector<objects::ObjectHandle> under_c;
    for (objects::ObjectHandle h : w.sim.planets()[rC].surface)
        if (w.store.owner(h) == pUnder) under_c.push_back(h);
    CHECK(under_c.size() == 2);
    const uint32_t fc = w.fleet(rC, pUnder);
    CHECK(fc != kNoFleet);
    auto run = [&w](const commands::EventData& ev) { return w.sim.execute(static_cast<uint8_t>(pUnder), ev); };
    auto launch = [&](objects::ObjectHandle u) {
        return run(fleet_management_event(kFleetLaunch, commands::kNoObject, commands::kNoObject, id(u)));
    };
    auto path_move = [&](uint32_t f, PlanetIndex to) {
        commands::EventData ev(commands::EventType::MoveThroughObjects);
        ev.set("object", id(w.sim.fleets()[f].object)).set_ids("waypoints", {id(w.sim.planets()[to].object)});
        return run(ev);
    };
    // No planet: refused for the target (InvalidTarget) when the gate lets it through, NotAllowed when it does not.
    const commands::EventData special = special_activate_event(commands::kNoObject, commands::kNoObject);

    // Linked battle pending, no queued conflict at all: not paused, the AI's commands run.
    CHECK(w.sim.queue_linked_battle() && !w.cm->in_queued_conflict(pEmpire));
    CHECK(!w.sim.story_block() && !w.sim.paused());
    CHECK(launch(under_c[0]) == commands::RejectReason::None);
    CHECK(run(special) == commands::RejectReason::InvalidTarget);

    // The AI invades B (its direct task-force path, not gated): the local Empire defends a queued land conflict.
    std::vector<objects::ObjectHandle> at_b;
    for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
        if (w.store.owner(h) == pUnder) at_b.push_back(h);
    CHECK(w.sim.launch_units(pUnder, rB, at_b) == commands::RejectReason::None);
    CHECK(w.sim.invade(pUnder, rB, at_b) == commands::RejectReason::None && w.cm->land_queue().size() == 1);
    CHECK(w.cm->in_queued_conflict(pEmpire));
    CHECK(w.sim.story_block() && w.sim.paused());
    // Every gated AI command is dropped now, whoever issued it.
    CHECK(launch(under_c[1]) == commands::RejectReason::NotAllowed);
    CHECK(std::find(w.sim.planets()[rC].surface.begin(), w.sim.planets()[rC].surface.end(), under_c[1]) !=
          w.sim.planets()[rC].surface.end());
    CHECK(path_move(fc, rA) == commands::RejectReason::NotAllowed && !w.sim.fleets()[fc].moving);
    CHECK(run(special) == commands::RejectReason::NotAllowed);
    // MoveObjectToObject has no gate in the original.
    commands::EventData move(commands::EventType::MoveObjectToObject);
    move.set("object", id(w.sim.fleets()[fc].object)).set("target", id(w.sim.planets()[rB].object));
    CHECK(run(move) == commands::RejectReason::None && w.sim.fleets()[fc].moving);

    // The flag cleared (the linked battle started): the queued conflict alone does not pause.
    w.sim.clear_linked_battle();
    CHECK(w.cm->in_queued_conflict(pEmpire) && !w.sim.story_block() && !w.sim.paused());
    CHECK(launch(under_c[1]) == commands::RejectReason::None);
    std::printf("linked battle gates: local player not in a queued conflict -> AI commands run; in one -> dropped\n");
}

// a1j t05 (A1_READINGS §31.7): GalacticSim::update freezes the mode frame on the paused query 0x4b2360, so the story
// block freezes it like the pause counter. 0x2be640 gates the hero spawn lists (0x3fc750) on the counter alone: they
// still run under the story block.
void test_story_block_freezes_frame() {
    World w({{pEmpire, rA, tInfantry}, {pEmpire, rB, tInfantry}, {pUnder, rB, tInfantry}, {pUnder, rC, tFrigate}},
            true);
    // #1412: only a named hero (or a structure-tied unit) respawns (0x48eb10): the hero is a named Corvette.
    if (w.rules.special.types.size() <= tCorvette) w.rules.special.types.resize(w.rules.types.size());
    w.rules.special.types[tCorvette].named_hero = true;
    const objects::ObjectHandle hero = w.sim.spawn_unit(pEmpire, rA, tCorvette);
    CHECK(w.store.exists(hero));
    // Linked battle pending, the local player in no queued conflict: not frozen.
    CHECK(w.sim.queue_linked_battle() && !w.sim.story_block());
    int32_t f = w.sim.frame();
    w.sim.update();
    CHECK(w.sim.frame() > f);

    // The local Empire defends a queued land conflict: the story block freezes the frame.
    std::vector<objects::ObjectHandle> at_b;
    for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
        if (w.store.owner(h) == pUnder) at_b.push_back(h);
    CHECK(w.sim.launch_units(pUnder, rB, at_b) == commands::RejectReason::None);
    CHECK(w.sim.invade(pUnder, rB, at_b) == commands::RejectReason::None);
    CHECK(w.sim.story_block() && w.sim.paused());
    // A respawn due now (0.01 s rounds to 0 frames): serviced under the story block although the frame stays.
    CHECK(w.sim.schedule_hero_respawn(hero, rA, 0.01f) && w.sim.respawns_pending(rA).size() == 1);
    f = w.sim.frame();
    w.sim.update();
    CHECK(w.sim.frame() == f);
    CHECK(w.sim.respawns_pending(rA).empty());
    // (The bare ConflictManager serviced the queued conflict in that tick's tail; skipping the state machines under the
    // block is the host gate's job, engine/apps/sim campaign_battles.cpp, tested in alamo_sim_battles_tests.)

    // The flag cleared, the pause counter raised: frozen, and the spawn lists wait.
    w.sim.clear_linked_battle();
    CHECK(!w.sim.story_block());
    w.sim.push_pause();
    f = w.sim.frame();
    CHECK(w.sim.schedule_hero_respawn(hero, rA, 0.01f) && w.sim.respawns_pending(rA).size() == 1);
    w.sim.update();
    CHECK(w.sim.frame() == f && w.sim.respawns_pending(rA).size() == 1);
    w.sim.pop_pause();
    std::printf("story block: frame frozen, hero spawn lists serviced; pause counter: frozen, spawn lists wait\n");
}

// without the story block (no linked battle record) a queued conflict of the local player leaves the frame
// running, and the frame stops as soon as the record is queued.
void test_story_block_not_frozen() {
    World w({{pEmpire, rB, tInfantry}, {pUnder, rB, tInfantry}, {pUnder, rC, tFrigate}}, true);
    std::vector<objects::ObjectHandle> at_b;
    for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
        if (w.store.owner(h) == pUnder) at_b.push_back(h);
    CHECK(w.sim.launch_units(pUnder, rB, at_b) == commands::RejectReason::None);
    CHECK(w.sim.invade(pUnder, rB, at_b) == commands::RejectReason::None);
    CHECK(w.cm->in_queued_conflict(pEmpire) && !w.sim.story_block() && !w.sim.paused());
    const int32_t f = w.sim.frame();
    CHECK(w.sim.queue_linked_battle() && w.sim.story_block());
    w.sim.update();
    CHECK(w.sim.frame() == f);
    w.sim.clear_linked_battle();
    CHECK(!w.sim.paused());
    std::printf("story block: no linked record -> not paused; record queued -> frame frozen\n");
}

// OI galactic: TACTICAL_GAPS 4.5 retreat finders, 4.2 land split, 4.8 corruption missions / super-weapon retreat,
// STRATEGIC_GAPS 1.1 survival-roll listener.
void test_oi_transitions() {
    {   // Finders: orbit controller first (Empire frigate orbiting C), then base owners, then neutral, then any.
        World w({{pEmpire, rA, tBarracks}, {pEmpire, rC, tFrigate}, {pUnder, rB, tInfantry}}, false);
        CHECK(w.cm->retreat_destination(pEmpire, rB) == rC);              // C: Empire controls its orbit (A is closer)
        CHECK(w.cm->retreat_destination_ground(pEmpire, rA) == rC);       // controller first; the first two ground calls do not exclude
        CHECK(w.cm->retreat_destination_ground(pEmpire, rA, true) == rA); // base owner first: A itself (distance 0)
        CHECK(w.cm->retreat_destination(pUnder, rB) == kInvalidPlanet || w.cm->retreat_destination(pUnder, rB) != rB);
        CHECK(w.cm->retreat_destination(pNeutral, rA) != rA);
    }
    {   // Land split: the defender's surface all starts; the attacker = lead (first non-hero) + reserve.
        World w({{pEmpire, rB, tInfantry}, {pEmpire, rB, tInfantry}, {pUnder, rB, tFrigate}}, false);
        w.crules.types[tInfantry].hero = false;
        std::vector<objects::ObjectHandle> rec;
        for (int i = 0; i < 3; ++i) rec.push_back(w.sim.spawn_unit(pUnder, rB, tInfantry));
        std::vector<objects::ObjectHandle> up;
        for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
            if (w.store.owner(h) == pUnder) up.push_back(h);
        if (!up.empty()) CHECK(w.sim.launch_units(pUnder, rB, up) == commands::RejectReason::None);
        ConflictInfo head;
        head.kind = ConflictKind::Land;
        head.planet = rB;
        head.attacker = pUnder;
        head.defender = pEmpire;
        head.units = {rec[1], rec[2]};  // the record names two of the three
        BattleForces d, a;
        w.cm->split_land_forces(head, d, a);
        CHECK(d.start.size() == 2 && d.reserve.empty());
        CHECK(a.start.size() == 1 && a.start[0] == rec[1] && a.reserve.size() == 2 && a.reserve[0] == rec[2] && a.reserve[1] == rec[0]);
        w.crules.preferred_pathfinder_types = {"INFANTRY"};
        w.cm->split_land_forces(head, d, a);
        CHECK(a.start.size() == 1 && a.start[0] == rec[1]);
        // #515 rule (a): the fleet lead (SetGUIIndex 999) goes first, ahead of Preferred_Pathfinder_Types; cleared, the
        // split is back to rule (b).
        const auto rec2 = static_cast<uint32_t>(w.store.id(rec[2]));
        CHECK(w.sim.execute(pUnder, commands::ev::set_gui_index(rec2, commands::kPathfinderGuiIndex)) == commands::RejectReason::None);
        w.cm->split_land_forces(head, d, a);
        CHECK(a.start.size() == 1 && a.start[0] == rec[2] && a.reserve.size() == 2 && a.reserve[0] == rec[1] && a.reserve[1] == rec[0]);
        CHECK(w.sim.execute(pUnder, commands::ev::set_gui_index(rec2, commands::kNoGuiIndex)) == commands::RejectReason::None);
        w.cm->split_land_forces(head, d, a);
        CHECK(a.start.size() == 1 && a.start[0] == rec[1]);
        // Raid: every unit in the limited mask, 1 <= limited <= max -> all record units start.
        w.crules.raid_limited_mask = kCatInfantry;
        w.crules.raid_max_limited = 2;
        w.crules.raid_max_heroes = 1;
        CHECK(w.cm->raid_force(pUnder, head.units));
        w.cm->split_land_forces(head, d, a);
        CHECK(a.start.size() == 2 && a.reserve.empty());
        w.crules.raid_required_faction = "Empire";
        CHECK(!w.cm->raid_force(pUnder, head.units));
    }
    {   // Corruption mission: no write-back (the losing attacker's fleet stays), the deaths still apply.
        World w({{pEmpire, rB, tFrigate}, {pUnder, rC, tFrigate}, {pUnder, rC, tCorvette}}, true);
        w.cm->config().human_choice = BattleChoice::Fight;
        BattleRequest got;
        w.cm->start_battle = [&](const BattleRequest& r) {
            got = r;
            return true;
        };
        w.arrive_at_b();
        CHECK(w.cm->battle_active());
        if (got.forces.size() == 2 && !got.forces[1].start.empty()) {
            BattleResult res;
            res.winner = pEmpire;
            res.destroyed = {got.forces[1].start[0]};
            w.cm->finish_corruption_mission(res);
            CHECK(!w.cm->battle_active() && w.cm->space_queue().empty() && !w.store.alive(got.forces[1].start[0]));
            bool moving = false;
            for (const FleetState& fl : w.sim.fleets()) moving = moving || (fl.alive && fl.owner == pUnder && fl.moving);
            CHECK(!moving && w.cm->log().size() == 1);
            int won = 0;
            for (const GalacticEvent& e : w.sim.events()) won += e.kind == GalacticEventKind::BattleWon;
            CHECK(won == 0);
        }
    }
    {   // Survival-roll listener: one call per combatant of the auto-resolve.
        World w({{pEmpire, rB, tFrigate}, {pEmpire, rB, tSB1}, {pUnder, rC, tFrigate}, {pUnder, rC, tFrigate}}, false);
        int calls = 0, survived = 0;
        w.cm->on_survival_roll = [&](int32_t owner, uint32_t type, bool s) {
            CHECK((owner == pEmpire || owner == pUnder) && type < tTypeCount);
            ++calls;
            survived += s ? 1 : 0;
        };
        w.arrive_at_b();
        CHECK(calls == 4 && survived <= calls && w.cm->log().size() == 1);
    }
}

// BATTLE_TRANSITIONS §3.3a: the retreat (0x2ba6c0) is one direct hop [P, dest] that ignores trade routes. Probe L1 systems
// t06 (retail FoC, 2026-10-31): A = Byss (Empire) - B = Kuat (Rebel station + fleet); C = Dantooine (Rebel barracks, no
// route). The Death Star fleet destroys Kuat with the TSW and loses the space battle (escort dead, Death Star alive, 0xb,
// winner Rebel). The Rebels have no Is_Super_Weapon_Killer -> R := the winner (TACTICAL_GAPS 4.8); the Rebel fleet jumps
// to Dantooine (finder 0x2aa400) without a route, the Rebel starbase is cleared, the Death Star stays, Kuat's derived
// owner is the Empire. pUnder plays the Rebels. `fighters_only`: the Rebel fleet has base speed 0 and stays in orbit.
struct ProbeRun {
    bool battle = false, retreat_r = false, departed = false, direct = false, arrived = false, stays = false;
    bool starbase_cleared = false, death_star_stays = false, owner_empire = false, destroyed = false, no_rebels = false;
    bool no_surface = false, invade_refused = false;  // 0x375220: a destroyed planet has no surface
    uint64_t digest = 0;
};

ProbeRun run_retreat_probe(bool fighters_only) {
    ProbeRun out;
    World w({{pEmpire, rA, tBarracks}, {pEmpire, rA, tDeathStar}, {pEmpire, rA, tFrigate}, {pUnder, rB, tSB2},
             {pUnder, rB, fighters_only ? tFighters : tFrigate}, {pUnder, rC, tBarracks}},
            true, false);
    w.cm->config().human_choice = BattleChoice::Fight;
    BattleRequest got;
    w.cm->start_battle = [&](const BattleRequest& r) {
        got = r;
        return true;
    };
    const uint32_t ef = w.fleet(rA, pEmpire), rf = w.fleet(rB, pUnder);
    CHECK(ef != kNoFleet && rf != kNoFleet);
    if (ef == kNoFleet || rf == kNoFleet) return out;
    const PlanetIndex hop[] = {rA, rB};
    CHECK(w.sim.move_fleet_path(pEmpire, ef, hop) == commands::RejectReason::None);
    for (int n = 0; n < 5000 && !w.cm->battle_active(); ++n) w.sim.update();
    out.battle = w.cm->battle_active() && got.info.planet == rB && got.info.attacker == pEmpire && got.info.defender == pUnder;
    if (!out.battle) return out;
    // TSW state 9: the shared destroy core only (orbit, starbase and owner stay; TSW_PLANET_DESTROY §5).
    CHECK(w.sim.tsw_destroy_planet(rB, pEmpire));
    objects::ObjectHandle escort{}, death_star{};
    for (uint32_t f : w.sim.fleets_at(rB, pEmpire))
        for (objects::ObjectHandle h : w.sim.fleets()[f].contents) {
            if (static_cast<uint32_t>(w.store.type(h)) == tFrigate) escort = h;
            if (static_cast<uint32_t>(w.store.type(h)) == tDeathStar) death_star = h;
        }
    CHECK(w.store.alive(escort) && w.store.alive(death_star));
    BattleResult res;
    res.winner = pUnder;
    res.victory = kVictoryAllDestroyed;
    res.destroyed = {escort};
    w.cm->finish_battle(res);
    out.retreat_r = !w.cm->log().empty() && w.cm->log().back().retreating == pUnder && w.cm->log().back().winner == pUnder;
    const PlanetState& kuat = w.sim.planets()[rB];
    out.starbase_cleared = !w.store.alive(kuat.starbase) && kuat.starbase_level == 0;
    const FleetState& rebel = w.sim.fleets()[rf];
    out.departed = rebel.alive && rebel.moving && rebel.to == rC && rebel.from == rB;
    // No route: hop factor 1.0, so the hop speed is the base speed (a route hop would be 5x).
    out.direct = out.departed && rebel.hop_speed == rebel.base_speed && rebel.base_speed > 0.0f;
    out.stays = rebel.alive && !rebel.moving && rebel.planet == rB;
    for (int n = 0; n < 5000 && w.sim.fleets()[rf].alive && w.sim.fleets()[rf].moving; ++n) w.sim.update();
    for (int n = 0; n < 3; ++n) w.sim.update();  // derived owner service
    out.arrived = !w.sim.fleets_at(rC, pUnder).empty() && w.sim.fleets_at(rB, pUnder).empty();
    out.death_star_stays = w.store.alive(death_star) && w.sim.fleet_containing(death_star) != kNoFleet &&
                           w.sim.fleets()[w.sim.fleet_containing(death_star)].planet == rB;
    out.destroyed = kuat.destroyed;
    out.owner_empire = kuat.owner == pEmpire;
    out.no_surface = w.sim.surface_accessible(rA) && !w.sim.surface_accessible(rB);
    out.invade_refused = w.sim.invade(pEmpire, rB, {}) == commands::RejectReason::NotAllowed;
    bool rebels = !w.sim.fleets_at(rB, pUnder).empty() || (w.store.alive(kuat.starbase) && kuat.starbase_owner == pUnder);
    for (objects::ObjectHandle h : kuat.structures) rebels = rebels || (w.store.alive(h) && w.store.owner(h) == pUnder);
    for (objects::ObjectHandle h : kuat.surface) rebels = rebels || (w.store.alive(h) && w.store.owner(h) == pUnder);
    out.no_rebels = !rebels;
    out.digest = w.digest();
    return out;
}

void test_retreat_direct_hop() {
    {   // (a) the probe: retail Kuat destroyed=true owner=EMPIRE starbase none, no Rebel object, Death Star still there.
        const ProbeRun r = run_retreat_probe(false);
        CHECK(r.battle && r.retreat_r && r.starbase_cleared);
        CHECK(r.departed && r.direct);
        CHECK(r.arrived && r.death_star_stays && r.destroyed && r.owner_empire && r.no_rebels);
        CHECK(r.no_surface && r.invade_refused);
        CHECK(run_retreat_probe(false).digest == r.digest);  // determinism
    }
    {   // (b) base speed 0 (fighters, no hyperspace member): refused, the fleet stays in orbit (not destroyed); the
        // starbase is still cleared (the starbase step does not depend on any fleet leaving).
        const ProbeRun r = run_retreat_probe(true);
        CHECK(r.battle && r.retreat_r && r.starbase_cleared);
        CHECK(!r.departed && r.stays && r.death_star_stays && r.destroyed);
    }
    {   // (c) the entry point: moving / own planet refused; connected planets get the route factor.
        World w({{pEmpire, rA, tFrigate}, {pUnder, rC, tBarracks}}, false, false);
        const uint32_t f = w.fleet(rA, pEmpire);
        CHECK(f != kNoFleet);
        if (f == kNoFleet) return;
        using commands::RejectReason;
        CHECK(w.sim.move_fleet_direct(pEmpire, f, rA) == RejectReason::NotAllowed);  // destination = its planet
        CHECK(!w.sim.fleets()[f].moving && w.sim.fleets()[f].planet == rA);
        CHECK(w.sim.move_fleet_direct(pUnder, f, rB) == RejectReason::NotOwner);
        CHECK(w.sim.move_fleet_direct(pEmpire, f, rB) == RejectReason::None);  // A - B joined: HS_Speed_Factor 5
        const FleetState& fl = w.sim.fleets()[f];
        CHECK(fl.moving && fl.to == rB && fl.hop_speed == fl.base_speed * 5.0f && fl.path.size() == 2);
        CHECK(w.sim.move_fleet_direct(pEmpire, f, rC) == RejectReason::NotAllowed);  // already in transit
        CHECK(fl.moving && fl.to == rB);
        for (int n = 0; n < 5000 && w.sim.fleets()[f].moving; ++n) w.sim.update();
        CHECK(!w.sim.fleets()[f].moving && w.sim.fleets()[f].planet == rB);
        // B - C has no route here: move_fleet's path finder fails, the direct hop does not.
        CHECK(w.sim.move_fleet(pEmpire, f, rC) != RejectReason::None && !w.sim.fleets()[f].moving);
        CHECK(w.sim.move_fleet_direct(pEmpire, f, rC) == RejectReason::None);
        CHECK(w.sim.fleets()[f].moving && w.sim.fleets()[f].hop_speed == w.sim.fleets()[f].base_speed);
    }
}

// t50: Land_Skirmish_Unit_Cap_By_Player_Count keys (players, cap): shipped 0,10, 1,10, 8,5.
void test_land_skirmish_unit_cap() {
    ConflictFactionInfo f;
    CHECK(f.unit_cap_for_players(2.0f) < 0.0f);  // no curve
    f.land_skirmish_unit_cap = {{0.0f, 10.0f}, {1.0f, 10.0f}, {8.0f, 5.0f}};
    CHECK(f.unit_cap_for_players(0.0f) == 10.0f);
    CHECK(f.unit_cap_for_players(1.0f) == 10.0f);
    CHECK(f.unit_cap_for_players(8.0f) == 5.0f);
    // skai (SKIRMISH_SETUP §6): 0 outside the curve, the integer part inside (2 players: 9.29 -> 9, 4: 7.86 -> 7).
    CHECK(f.unit_cap_for_players(20.0f) == 0.0f);
    CHECK(f.unit_cap_for_players(-3.0f) == 0.0f);
    CHECK(f.unit_cap_for_players(2.0f) == 9.0f);
    CHECK(f.unit_cap_for_players(4.0f) == 7.0f);
    f.land_skirmish_unit_cap = {{8.0f, 5.0f}, {0.0f, 10.0f}, {1.0f, 10.0f}};  // sorted by x on use
    CHECK(f.unit_cap_for_players(2.0f) == 9.0f);
    CHECK(f.unit_cap_for_players(4.5f) < f.unit_cap_for_players(2.0f));  // never rises with more players
}

// story t07 (BT §2.9.6): LINK_TACTICAL Param12 at the end of a linked battle. The human Empire attacks the AI Underworld at
// B (land: two infantry and a barracks on the surface; space: a frigate fleet). The loser would retreat (R = defender);
// with a resolution won by the human that retreat is skipped and the resolution runs instead. An AI winner: nothing.
void test_linked_resolution() {
    using LR = LinkedResolution;
    struct Case {
        bool space;
        LR res;
        int32_t winner;
        size_t under_units, under_structures;  // Underworld at B afterwards (surface units / structures; space: fleets in orbit)
    };
    for (const Case& c : {Case{false, LR::None, pEmpire, 0, 1}, Case{false, LR::RetreatPlayer, pEmpire, 2, 1},
                          Case{false, LR::RetreatAi, pEmpire, 0, 0}, Case{false, LR::DestroyAi, pEmpire, 0, 0},
                          Case{false, LR::DestroyAi, pUnder, 2, 1}, Case{true, LR::RetreatPlayer, pEmpire, 1, 0},
                          Case{true, LR::DestroyAi, pEmpire, 0, 0}}) {
        std::vector<StartingForce> f = {{pEmpire, rA, tInfantry}};
        if (c.space) f.insert(f.end(), {{pEmpire, rB, tFrigate}, {pUnder, rB, tFrigate}, {pUnder, rB, tCorvette}});
        else f.insert(f.end(), {{pUnder, rB, tInfantry}, {pUnder, rB, tInfantry}, {pUnder, rB, tBarracks}});
        World w(std::move(f), true);
        w.cm->start_battle = [](const BattleRequest&) { return true; };
        ConflictManager::LinkedBattle b;
        b.kind = c.space ? ConflictKind::Space : ConflictKind::Land;
        b.planet = rB;
        b.attacker = pEmpire;
        b.defender = pUnder;
        b.map = "M";
        CHECK(w.cm->start_linked(b) && w.cm->battle_active());
        BattleResult r;
        r.winner = c.winner;
        r.retreated = c.winner == pEmpire ? pUnder : kNoPlayer;
        w.cm->finish_battle(r, c.res);
        size_t units = 0, structures = 0;
        if (c.space) {
            for (uint32_t fi : w.sim.fleets_at(rB, pUnder))
                if (w.sim.fleets()[fi].alive && !w.sim.fleets()[fi].moving) ++units;
        } else {
            for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
                if (w.store.alive(h) && w.store.owner(h) == pUnder) ++units;
            for (objects::ObjectHandle h : w.sim.planets()[rB].structures)
                if (w.store.alive(h) && w.store.owner(h) == pUnder) ++structures;
        }
        std::printf("linked resolution %s %d, winner %d: Underworld at B %zu unit(s)/fleet(s), %zu structure(s)\n", c.space ? "space" : "land",
                    static_cast<int>(c.res), c.winner, units, structures);
        CHECK(units == c.under_units && structures == c.under_structures && !w.cm->battle_active());
    }
}

// story t07 (BT §2.3 rules 2 / 3, TACTICAL_GAPS §4.2 rule (a)): a sandbox linked battle's human side with Param6 (forced type)
// and Param14 (flagship split). Space: the human Empire's frigate + two corvettes at B against the AI Underworld.
void test_linked_sandbox_split() {
    struct Case {
        uint32_t forced;
        bool flagship;
        size_t start, reserve;
        uint32_t start_type;
        uint32_t lead_type = kNoIndex;  // #515: the first unit of this type is made its fleet's lead (SetGUIIndex 999)
    };
    // Rule 3 picks the fleet lead (0x2bd500 reads UI record +0x32, #515); with no lead the cap split applies.
    for (const Case& c : {Case{tCorvette, true, 1, 2, tCorvette}, Case{kNoIndex, true, 1, 2, tCorvette, tCorvette},
                          Case{kNoIndex, true, 3, 0, kNoIndex}, Case{kNoIndex, false, 3, 0, kNoIndex, tCorvette},
                          Case{kNoIndex, false, 3, 0, kNoIndex}, Case{tDeathStar, false, 3, 0, kNoIndex}}) {
        World w({{pEmpire, rB, tFrigate}, {pEmpire, rB, tCorvette}, {pEmpire, rB, tCorvette}, {pUnder, rB, tFrigate}}, true);
        w.cm->start_battle = [](const BattleRequest&) { return true; };
        if (c.lead_type != kNoIndex) {
            bool set = false;
            for (uint32_t fi : w.sim.fleets_at(rB, pEmpire))
                for (objects::ObjectHandle m : w.sim.fleets()[fi].contents)
                    if (!set && static_cast<uint32_t>(w.store.type(m)) == c.lead_type) {
                        set = w.sim.execute(pEmpire, commands::ev::set_gui_index(static_cast<uint32_t>(w.store.id(m)), commands::kPathfinderGuiIndex)) ==
                              commands::RejectReason::None;
                    }
            CHECK(set);
        }
        ConflictManager::LinkedBattle b;
        b.kind = ConflictKind::Space;
        b.planet = rB;
        b.attacker = pEmpire;
        b.defender = pUnder;
        b.map = "M";
        b.sandbox = true;
        b.forced_type = c.forced;
        b.flagship_split = c.flagship;
        CHECK(w.cm->start_linked(b));
        const BattleRequest& q = w.cm->active_request();
        CHECK(q.forces.size() == 2 && q.forces[0].start.empty() && q.forces[0].reserve.empty());  // the AI defender: nothing
        if (q.forces.size() != 2) continue;
        const BattleForces& a = q.forces[1];
        std::printf("linked sandbox space forced %u flagship %d: start %zu reserve %zu\n", c.forced, c.flagship ? 1 : 0, a.start.size(),
                    a.reserve.size());
        CHECK(a.start.size() == c.start && a.reserve.size() == c.reserve);
        if (c.start_type != kNoIndex && !a.start.empty()) CHECK(static_cast<uint32_t>(w.store.type(a.start[0])) == c.start_type);
    }
    // Land: the record units are the Empire's infantry that already landed on B (a link fired by STORY_LAND_ON / DEPLOY):
    // the forced type leads, the other record unit waits in the reserve; not sandbox: nobody.
    for (const bool sandbox : {true, false}) {
        World w({{pEmpire, rB, tInfantry}, {pEmpire, rB, tInfantry}, {pUnder, rB, tBarracks}}, true);
        w.cm->start_battle = [](const BattleRequest&) { return true; };
        ConflictManager::LinkedBattle b;
        b.kind = ConflictKind::Land;
        b.planet = rB;
        b.attacker = pEmpire;
        b.defender = pUnder;
        b.map = "M";
        b.sandbox = sandbox;
        b.forced_type = tInfantry;
        for (objects::ObjectHandle h : w.sim.planets()[rB].surface)
            if (w.store.owner(h) == pEmpire) b.units.push_back(h);
        CHECK(b.units.size() == 2);
        const objects::ObjectHandle first = b.units.empty() ? objects::ObjectHandle{} : b.units[0];
        CHECK(w.cm->start_linked(b));
        const BattleRequest& q = w.cm->active_request();
        CHECK(q.forces.size() == 2);
        if (q.forces.size() != 2) continue;
        std::printf("linked land %s: attacker start %zu reserve %zu\n", sandbox ? "sandbox" : "plain", q.forces[1].start.size(),
                    q.forces[1].reserve.size());
        if (sandbox) CHECK(q.forces[1].start.size() == 1 && q.forces[1].start[0] == first && q.forces[1].reserve.size() == 1);
        else CHECK(q.forces[1].start.empty() && q.forces[1].reserve.empty());
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_galactic_conflict_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("contrast\n");
    test_contrast_parse();
    std::printf("auto-resolve\n");
    test_auto_resolve_basic();
    test_auto_resolve_unit_strength();
    test_hero_respawn_after_battle();
    test_company_survivors();
    test_respawn_tied_to_structure();
    test_auto_resolve_rules();
    test_auto_resolve_one_shot();  // #193
    test_defeated_starbase_removed();
    test_conflict_gather_order();
    test_conflict_gathers_incoming();
    std::printf("force split\n");
    test_force_split();
    test_space_reserve_groups();
    std::printf("ai auto-resolve\n");
    test_ai_auto_resolve();
    std::printf("human fight\n");
    test_overrun_strength();
    test_autoresolve_bypass_rules();
    test_human_fight();
    test_attacker_fleet_lead_first();
    test_map_picker_store();
    test_human_retreat_after_battle();
    for (const bool marked : {false, true})  // #1821
        for (const bool retreat : {false, true}) test_two_fleet_invasion(marked, retreat);
    std::printf("pending choice\n");
    test_pending_choice();
    test_always_auto_resolve();
    test_change_owner_drops_queued();
    test_change_owner_evacuates_local_player();  // #189
    std::printf("land invasion\n");
    test_land_invasion();
    test_invasion_survivor_limit();
    test_land_planet_combatant();  // #558
    test_fleet_land_on_foreign_surface();
    test_garrison_lift();
    test_invade_event_gates();
    test_linked_battle_gates();
    test_story_block_freezes_frame();
    test_story_block_not_frozen();
    test_p4_set_retreating();  // P4 sim
    test_cargo_losses();       // BT §4.4 loss records for carried units
    test_auto_resolve_bounty();  // a2m r2
    test_structure_handoff();
    test_orbital_structure_is_no_ground_base();
    test_orbital_auto_resolve();
    test_orbital_map_auto_resolve();
    test_auto_resolve_loss_list();
    test_passengers_auto_resolve();
    test_p4_resolve_battle();  // P4 sim
    std::printf("oi transitions\n");
    test_oi_transitions();  // OI galactic
    std::printf("retreat direct hop\n");
    test_retreat_direct_hop();  // BATTLE_TRANSITIONS §3.3a
    std::printf("land skirmish unit cap\n");
    test_land_skirmish_unit_cap();  // t50
    std::printf("linked battle params (story t07)\n");
    test_linked_resolution();
    test_linked_sandbox_split();
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_galactic_conflict_tests: all passed\n");
    return 0;
}
