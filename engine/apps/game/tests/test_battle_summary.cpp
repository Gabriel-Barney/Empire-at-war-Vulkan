// Playtest 2 t13 (alamo_game_battle_summary_tests): the auto-resolve results screen figures (battle_summary.hpp).
//   * data-free: bounty rule (override beats category, first matching category, unknown 0), loss values (cost 0 skipped),
//     #1150 efficiency by combat power (complementary percentages, floor(x + 0.5); nothing lost -> 0 for you) and the
//     salvage line's visibility;
//   * FoC data (ALAMO_FOC_DATA, skipped when unset): Default_Bounty_By_Category_SP read from GameConstants (Infantry 5,
//     Capital 500, ...), Override_Bounty_SP honoured on a real type, every type's bounty >= 0 and some type > 0.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "alamo/game/battle_summary.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/objects/type_fields.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;

using ::alamo::test::g_fail;

namespace {

void test_rules() {
    game::BountyTable t;
    t.entries = {{0x1, 5.0f}, {0x2, 50.0f}, {0x4, 500.0f}, {0x0, 9999.0f}};  // the last never matches (unknown category name)
    CHECK(game::bounty_of(t, false, 0.0f, 0x1) == 5);
    CHECK(game::bounty_of(t, false, 0.0f, 0x2) == 50);
    CHECK(game::bounty_of(t, false, 0.0f, 0x4) == 500);
    CHECK(game::bounty_of(t, false, 0.0f, 0x3) == 50);    // a2m r2 (A2M_R2_RE_B §2.2): the largest matching default
    CHECK(game::bounty_of(t, false, 0.0f, 0x5) == 500);
    CHECK(game::bounty_of(t, false, 0.0f, 0x8) == 0);     // no category matches
    CHECK(game::bounty_of(t, false, 0.0f, 0) == 0);
    CHECK(game::bounty_of(t, true, 1800.0f, 0x1) == 1800);  // Override_Bounty_SP beats the category
    CHECK(game::bounty_of(t, true, 0.0f, 0x1) == 0);        // an override of 0 stays 0
    CHECK(game::bounty_of(t, true, -7.0f, 0x1) == 5);       // a negative override means "category default"
    CHECK(game::bounty_of(t, true, 12.5f, 0x1) == 13);      // rounded half away from zero

    // #1150 (0x8a0e6 / 0x8b345..0x8b424 [H]): efficiency by combat power over the destroyed units costing > 0.
    // Local player 3 (units 0..3) against player 5 (units 4..8); one of ours and three of theirs gone.
    const std::vector<game::ArUnitRecord> u = {
        {3, true, 200, 100.0f}, {3, false, 300, 50.0f}, {3, false, 0, 10.0f}, {3, false, 100, 5.0f},
        {5, true, 400, 250.0f}, {5, true, 100, 50.0f},  {5, true, 0, 900.0f}, {5, false, 250, 70.0f}, {5, false, 80, 1.0f}};
    const game::ArSummary s = game::summarize_auto_resolve(u, 3);
    CHECK(s.units_total == 9 && s.units_lost[0] == 1 && s.units_lost[1] == 3);
    CHECK(s.loss_value[0] == 200 && s.loss_value[1] == 500);  // the cost-0 unit has no value
    CHECK(s.power_lost[0] == 100.0 && s.power_lost[1] == 300.0);  // nor power: its 900 does not count
    CHECK(s.efficiency[0] == 75 && s.efficiency[1] == 25);  // 300 / 400 (by credits it would read 71)
    const game::ArSummary again = game::summarize_auto_resolve(u, 3);
    CHECK(again.efficiency[0] == s.efficiency[0] && again.power_lost[1] == s.power_lost[1]);
    // floor(x + 0.5): 2 / 3 -> 66.67 -> 67; 1 / 8 -> 12.5 -> 13.
    const std::vector<game::ArUnitRecord> third = {{3, true, 1, 1.0f}, {5, true, 1, 2.0f}};
    CHECK(game::summarize_auto_resolve(third, 3).efficiency[0] == 67);
    const std::vector<game::ArUnitRecord> eighth = {{3, true, 1, 7.0f}, {5, true, 1, 1.0f}};
    CHECK(game::summarize_auto_resolve(eighth, 3).efficiency[0] == 13 && game::summarize_auto_resolve(eighth, 3).efficiency[1] == 87);

    // Nothing lost on either side: 0 % for you, 100 % for the enemy, win or loss (the port read 100 on a win).
    const std::vector<game::ArUnitRecord> none = {{3, false, 100, 5.0f}, {5, false, 100, 5.0f}};
    CHECK(game::summarize_auto_resolve(none, 3).efficiency[0] == 0 && game::summarize_auto_resolve(none, 3).efficiency[1] == 100);
    // Losing everything while killing nothing valued: 0 %.
    const std::vector<game::ArUnitRecord> wiped = {{3, true, 100, 5.0f}, {5, false, 100, 5.0f}};
    const game::ArSummary w = game::summarize_auto_resolve(wiped, 3);
    CHECK(w.efficiency[0] == 0 && w.efficiency[1] == 100);
    // Killing everything while losing nothing: 100 %.
    const std::vector<game::ArUnitRecord> clean = {{3, false, 100, 5.0f}, {5, true, 100, 5.0f}};
    CHECK(game::summarize_auto_resolve(clean, 3).efficiency[0] == 100);
    // Empty input is safe.
    const game::ArSummary e = game::summarize_auto_resolve({}, 3);
    CHECK(e.units_total == 0 && e.efficiency[0] == 0);

    // #1150 (0x895c5..0x895dd [H]): the salvage line shows the collected credits when > 0, or 0 for a faction that
    // benefits from corruption; otherwise it is hidden (-1).
    CHECK(game::battle_end_bounty_shown(0, false) == -1);
    CHECK(game::battle_end_bounty_shown(0, true) == 0);
    CHECK(game::battle_end_bounty_shown(350, false) == 350 && game::battle_end_bounty_shown(350, true) == 350);
}

void test_data(const char* foc) {
    game::GameData data;
    std::string err;
    if (!game::load_game_data(foc, {}, data, &err)) {
        std::printf("FAIL load_game_data: %s\n", err.c_str());
        ++g_fail;
        return;
    }
    const game::BountyTable table = game::load_bounty_table(data.db.constants(), data.types);
    CHECK(table.entries.size() == 11);  // GameConstants: Infantry .. LandHero
    if (table.entries.size() == 11) {
        CHECK(table.entries[0].amount == 5 && table.entries[0].categories != 0);    // Infantry
        CHECK(table.entries[8].amount == 500 && table.entries[8].categories != 0);  // Capital
    }
    int64_t max_bounty = 0;
    uint32_t with_override = 0, positive = 0;
    for (objects::TypeIndex t = 0; t < data.types.size(); ++t) {
        const int64_t b = game::type_bounty(table, data.types, t);
        CHECK(b >= 0);
        max_bounty = std::max(max_bounty, b);
        if (b > 0) ++positive;
        if (!data.types.get_string(t, "Override_Bounty_SP").empty()) {
            ++with_override;
            // a2m r2: the value as written (the typed view's get_int reads 0 for this field).
            CHECK(b == std::max<int64_t>(0, static_cast<int64_t>(objects::c_atof(data.types.get_string(t, "Override_Bounty_SP")))));
        }
    }
    CHECK(positive > 100 && with_override >= 1 && max_bounty >= 500);
    // Infantry units carry the category bounty: a Stormtrooper squad member type or any type whose CategoryMask is Infantry.
    const uint64_t infantry = table.entries.empty() ? 0 : table.entries[0].categories;
    bool found_infantry = false;
    for (objects::TypeIndex t = 0; t < data.types.size() && !found_infantry; ++t)
        if (infantry != 0 && data.types.get_mask(t, "CategoryMask") == infantry &&
            data.types.get_string(t, "Override_Bounty_SP").empty()) {
            CHECK(game::type_bounty(table, data.types, t) == 5);
            found_infantry = true;
        }
    CHECK(found_infantry);
    {  // mcx4 t09 (legacy docs/re/A2M_R2_RE_B.md §2.2): a skirmish reads Default_Bounty_By_Category_MP and Override_Bounty_MP.
       // FoC sets them like the _SP fields, except that Exploding_Container has an SP override (0) and no MP one.
       // ledger: verifies GameConstants.Default_Bounty_By_Category_MP
       // ledger: verifies GameObjectType.Override_Bounty_MP
        const game::BountyTable mp = game::load_bounty_table(data.db.constants(), data.types, true);
        CHECK(mp.entries.size() == 11 && (mp.entries.size() < 9 || mp.entries[8].amount == 500));
        const objects::TypeIndex pf = data.types.resolve_name("Pirate_Frigate"), ec = data.types.resolve_name("Exploding_Container");
        CHECK(pf != objects::kNone && game::type_bounty(mp, data.types, pf, true) == 1800);
        if (ec != objects::kNone) CHECK(game::type_bounty(table, data.types, ec) == 0);  // SP override 0: no category fallback
        // A type with neither override: the MP category default, as for SP (the tables are equal in FoC).
        CHECK(game::type_bounty(mp, data.types, data.types.resolve_name("Star_Destroyer"), true) ==
              game::type_bounty(table, data.types, data.types.resolve_name("Star_Destroyer")));
    }
    std::printf("battle_summary data: %zu bounty rows, %u types with a bounty (max %lld), %u overrides\n", table.entries.size(),
                positive, static_cast<long long>(max_bounty), with_override);
}

}  // namespace

// Playtest QA D1 / V1: one battle's records only, per owner and type.
void test_losses() {
    // #1818: by name whatever the type order, one row per name, no row for a type without a score cost or for a named hero,
    // and nobody's units on neither side.
    const std::vector<game::LostType> types = {{100, false, U"Quasar"}, {100, false, U"Armored Freerunner"}, {0, false, U"Fighter"},
                                               {100, true, U"Hero"},    {50, false, U"Heavy Tracker"},      {60, false, U"Quasar"}};
    const game::BattleLossRecord dead[] = {{1, 0}, {1, 1}, {1, 2}, {1, 3}, {1, 4}, {1, 5}, {1, 4}, {0, 4}, {2, 1}, {-1, 0}};
    const auto lists = game::list_battle_losses(dead, 1, [&](uint32_t type) { return types.at(type); });
    const auto is = [](const std::vector<game::LossRow>& rows, std::vector<std::pair<uint32_t, uint32_t>> want) {
        return std::equal(rows.begin(), rows.end(), want.begin(), want.end(),
                          [](const game::LossRow& r, const auto& w) { return r.type == w.first && r.count == w.second; });
    };
    CHECK(is(lists[0].units, {{1, 1}, {4, 2}, {0, 2}}) && is(lists[0].heroes, {{3, 1}}));
    CHECK(is(lists[1].units, {{1, 1}, {4, 1}}) && lists[1].heroes.empty());
    CHECK(game::list_battle_losses({}, 1, [&](uint32_t type) { return types.at(type); })[0].units.empty());
    // t41: the campaign score counts from the same records (owner -1 is nobody's kill).
    const game::BattleLossRecord mixed[] = {{1, 7}, {1, 7}, {0, 3}, {2, 9}, {-1, 4}};
    const game::BattleKillCount k = game::count_battle_kills(mixed, 0);
    CHECK(k.kills == 3 && k.losses == 1);
    const game::BattleKillCount none = game::count_battle_kills({}, 0);
    CHECK(none.kills == 0 && none.losses == 0);
}

int main() {
    test_rules();
    test_losses();
    if (const char* foc = std::getenv("ALAMO_FOC_DATA"); foc && *foc) {
        test_data(foc);
    } else {
        std::printf("alamo_game_battle_summary_tests: ALAMO_FOC_DATA not set: data checks skipped\n");
    }
    if (g_fail) {
        std::printf("alamo_game_battle_summary_tests: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_game_battle_summary_tests: OK\n");
    return 0;
}
