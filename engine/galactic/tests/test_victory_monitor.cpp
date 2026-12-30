// alamo_galactic_victory_monitor_tests (#888): the galactic victory monitor (victory_monitor.hpp) against a fake
// VictoryHost that records every condition test. Records, the test wrapper and declaration, claims, the story claim,
// the hold with its deferred tests and replay.
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

#include "alamo/galactic/victory_monitor.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using namespace alamo::galactic;

using ::alamo::test::g_fail;

namespace {

struct FakePlayer {
    std::string faction;  // empty = no faction
    bool neutral = false;
    bool human = false;
    bool ai = false;
};

class FakeHost final : public VictoryHost {
public:
    std::vector<FakePlayer> players;
    int32_t now = 0;
    // {player, condition} pairs that pass; every test is recorded in order.
    std::vector<std::pair<int32_t, VictoryCondition>> passing;
    mutable std::vector<std::tuple<int32_t, VictoryCondition, const VictorySide*>> tested;

    size_t player_count() const override { return players.size(); }
    bool no_victory_faction(int32_t p) const override {
        return players[static_cast<size_t>(p)].faction.empty() || players[static_cast<size_t>(p)].neutral;
    }
    std::string_view faction_name(int32_t p) const override { return players[static_cast<size_t>(p)].faction; }
    bool human(int32_t p) const override { return players[static_cast<size_t>(p)].human; }
    bool ai(int32_t p) const override { return players[static_cast<size_t>(p)].ai; }
    int32_t frame() const override { return now; }
    bool condition_met(const VictorySide& side, VictoryCondition k, int32_t p) const override {
        tested.emplace_back(p, k, &side);
        for (const auto& e : passing)
            if (e.first == p && e.second == k) return true;
        return false;
    }
};

// Empire (human, Starting_Active_Player), Rebel (AI), Neutral, and a player without a faction.
FakeHost make_host() {
    FakeHost h;
    h.players = {{"Empire", false, true, false}, {"Rebel", false, false, true}, {"Neutral", true, false, false}, {"", false, false, false}};
    return h;
}

VictoryRules make_rules() {
    VictoryRules r;
    r.starting_active_faction = "EMPIRE";  // case-insensitive
    r.human.conditions = {VictoryCondition::AllPlanetsControlled, VictoryCondition::Unknown, VictoryCondition::CreditsAccrued};
    r.ai.conditions = {VictoryCondition::ControlNamedPlanets};
    return r;
}

void test_records() {
    FakeHost h = make_host();
    GalacticVictory s;
    GalacticVictoryMonitor m(h, s);
    m.set_rules(make_rules());
    // Empire: its two known Human_ conditions (Unknown skipped); Rebel: its AI_ condition plus the implicit type 1; the
    // neutral and the faction-less player: none.
    CHECK(s.records.size() == 4);
    CHECK(s.records[0].player == 0 && s.records[0].type == VictoryCondition::AllPlanetsControlled && s.records[0].human_side);
    CHECK(s.records[1].player == 0 && s.records[1].type == VictoryCondition::CreditsAccrued);
    CHECK(s.records[2].player == 1 && s.records[2].type == VictoryCondition::ControlNamedPlanets && !s.records[2].human_side);
    CHECK(s.records[3].player == 1 && s.records[3].type == VictoryCondition::OpponentControlsNoPlanets && s.records[3].implicit);
    CHECK((s.side == std::vector<uint8_t>{1, 2, 0, 0}));
    CHECK(!GalacticVictoryMonitor::ai_player(h, s, 0) && GalacticVictoryMonitor::ai_player(h, s, 1));
    CHECK(!GalacticVictoryMonitor::ai_player(h, s, 2) && !GalacticVictoryMonitor::ai_player(h, s, 9));

    // Without a Starting_Active_Player the Is_Human players take the Human_ list; an empty AI_ list adds no implicit type 1.
    VictoryRules r = make_rules();
    r.starting_active_faction.clear();
    r.ai.conditions.clear();
    m.set_rules(r);
    CHECK(s.records.size() == 2 && s.records[0].player == 0);
    CHECK((s.side == std::vector<uint8_t>{1, 2, 0, 0}));
}

void test_declare() {
    FakeHost h = make_host();
    GalacticVictory s;
    GalacticVictoryMonitor m(h, s);
    m.set_rules(make_rules());
    h.now = 100;
    CHECK(!m.test(0, VictoryCondition::ControlNamedPlanets));  // no record of that type
    CHECK(h.tested.empty());
    CHECK(!m.test(0, VictoryCondition::AllPlanetsControlled));  // tested, fails
    CHECK(h.tested.size() == 1 && std::get<2>(h.tested[0]) == &s.rules.human);
    // The implicit type 1 is tested with the no-filter side, not the AI_ list.
    h.passing = {{1, VictoryCondition::OpponentControlsNoPlanets}};
    CHECK(m.test(1, VictoryCondition::OpponentControlsNoPlanets));
    CHECK(std::get<2>(h.tested.back()) != &s.rules.ai && std::get<2>(h.tested.back())->conditions.empty());
    CHECK(s.claims.size() == 1 && s.claims[0].player == 1 && s.claims[0].frame == 100 && s.claims[0].countdown == 30);
    CHECK(GalacticVictoryMonitor::declared(s) == &s.claims[0]);
    // Once declared: true only for the declared {type, player}, no further condition test.
    const size_t n = h.tested.size();
    h.passing.push_back({0, VictoryCondition::AllPlanetsControlled});
    CHECK(!m.test(0, VictoryCondition::AllPlanetsControlled));
    CHECK(m.test(1, VictoryCondition::OpponentControlsNoPlanets));
    CHECK(h.tested.size() == n && s.claims.size() == 1);
    // claim(): one per {player, type}; an invalid player is ignored.
    m.claim(1, 3, 5);
    m.claim(1, 3, 9);
    m.claim(7, 3, 5);
    CHECK(s.claims.size() == 2 && s.claims[1].countdown == 5);
}

void test_tests_order() {
    FakeHost h = make_host();
    GalacticVictory s;
    GalacticVictoryMonitor m(h, s);
    m.tests({VictoryCondition::AllPlanetsControlled});  // no records: nothing tested
    CHECK(h.tested.empty());
    m.set_rules(make_rules());
    h.passing = {{0, VictoryCondition::CreditsAccrued}, {1, VictoryCondition::OpponentControlsNoPlanets}};
    m.tests({VictoryCondition::AllPlanetsControlled, VictoryCondition::CreditsAccrued, VictoryCondition::OpponentControlsNoPlanets});
    // Player 0's types in order; its second passes and stops the walk before player 1.
    CHECK(h.tested.size() == 2 && std::get<0>(h.tested[1]) == 0 && std::get<1>(h.tested[1]) == VictoryCondition::CreditsAccrued);
    CHECK(s.claims.size() == 1 && s.claims[0].player == 0);
}

void test_hold_and_story() {
    FakeHost h = make_host();
    GalacticVictory s;
    GalacticVictoryMonitor m(h, s);
    m.set_rules(make_rules());
    m.hold_raise();
    m.hold_raise();
    CHECK(s.hold == 2);
    h.passing = {{0, VictoryCondition::CreditsAccrued}, {1, VictoryCondition::ControlNamedPlanets}};
    CHECK(!m.test(1, VictoryCondition::ControlNamedPlanets));
    CHECK(!m.test(0, VictoryCondition::CreditsAccrued));
    CHECK(!m.test(1, VictoryCondition::ControlNamedPlanets));  // no duplicate
    CHECK(h.tested.empty() && s.claims.empty());
    CHECK((s.deferred == std::vector<std::pair<int32_t, uint8_t>>{{1, 9}, {0, 2}}));
    m.hold_release();  // 2 -> 1: no replay
    CHECK(s.hold == 1 && s.deferred.size() == 2);
    m.hold_release();  // 1 -> 0: replay in queue order; the first declaration stops it
    CHECK(s.hold == 0 && s.deferred.empty());
    CHECK(h.tested.size() == 1 && s.claims.size() == 1 && s.claims[0].player == 1 && s.claims[0].type == 9);
    m.hold_release();  // at 0: nothing
    CHECK(s.hold == 0);
    s.hold = -3;
    m.hold_raise();  // a negative hold raises to 1
    CHECK(s.hold == 1);

    // The story claim: every level released, no replay; registered without a record.
    GalacticVictory t;
    GalacticVictoryMonitor ms(h, t);
    ms.set_rules(make_rules());
    ms.hold_raise();
    ms.test(0, VictoryCondition::CreditsAccrued);
    h.now = 40;
    CHECK(!ms.story(9, false));
    CHECK(ms.story(0, false));
    CHECK(t.hold == 0 && t.deferred.size() == 1);
    CHECK(t.claims.size() == 1 && t.claims[0].type == GalacticVictoryMonitor::kStoryClaim && t.claims[0].countdown == 210);
    CHECK(GalacticVictoryMonitor::declared(t) == &t.claims[0]);
    CHECK(!ms.test(0, VictoryCondition::StoryTriggered));
    GalacticVictory u;
    GalacticVictoryMonitor(h, u).story(2, true);  // the neutral player: valid, no records needed
    CHECK(u.claims.size() == 1 && u.claims[0].countdown == 30 && GalacticVictoryMonitor::registered(u, 2, 0x10));
}

}  // namespace

ALAMO_TEST_MAIN("alamo_galactic_victory_monitor_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    test_records();
    test_declare();
    test_tests_order();
    test_hold_and_story();
    return ::alamo::test::report("alamo_galactic_victory_monitor_tests");
}
