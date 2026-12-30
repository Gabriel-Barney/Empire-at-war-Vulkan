#include "skirmish_result.hpp"

#include "alamo/core/log.hpp"
#include "alamo/test/runner.hpp"

#define EXPECT(condition) do { if (!(condition)) { alamo::log::errorf("skirmish", "%d: %s", __LINE__, #condition); return 1; } } while (false)

ALAMO_TEST_MAIN("alamo_headless_skirmish_verdict_tests") {
    using namespace alamo;
    alamo_headless::SkirmishResult run;
    EXPECT(!run.ended_before(100));
    EXPECT(run.json(true, 100).find(R"("battle": null)") != std::string::npos);
    run.battle = sim::TacticalConclusion{99, std::nullopt, galactic::kVictoryAllRetreated, false};
    EXPECT(!run.ended_before(100));
    run.battle->winner = "none";
    EXPECT(run.ended_before(100));
    run.battle->winner = "Side B";
    EXPECT(run.ended_before(100));
    EXPECT(!run.ended_before(99));
    EXPECT(!run.station_held());
    run.battle->starbase_lost = true;
    EXPECT(run.station_held());
    run.battle->starbase_lost = false;
    run.battle->victory = galactic::kVictoryAllDestroyed;
    EXPECT(run.station_held());
    EXPECT(run.battle->victory_name() == "all-destroyed");
    run.battle->victory = 14;
    EXPECT(run.battle->victory_name() == "14");

    EXPECT(!run.combat());
    run.orders = 3;
    EXPECT(!run.combat());
    run.shots = 1;
    EXPECT(run.combat());
    run.pads = run.prebuilt = 20;
    EXPECT(!run.land_base());
    run.start_off[0] = 100;
    run.start_off[1] = 0;
    EXPECT(run.land_base());
    run.start_off[1] = 100.1;
    EXPECT(!run.land_base());
    run.start_off[1] = 10;
    run.lua_errors = 1;
    EXPECT(!run.lua_ok() && !run.land_base());
    run.retail_lua_errors = 1;
    EXPECT(run.lua_ok() && run.land_base());
    run.pads = 19;
    EXPECT(!run.land_base());
    run.prebuilt = 19;
    EXPECT(!run.land_base());
    EXPECT(!run.all_proposed());
    run.observe_stat("~ proposed Need_To_Secure_Contestable_Land", 2);
    run.observe_stat("~ proposed Need_To_Secure_Contestable_Escorted_Land", 1);
    run.observe_stat("~ proposed Need_To_PreDefend_Structure_Other", 1);
    EXPECT(!run.all_proposed());
    run.observe_stat("~ proposed Need_To_PreDefend_Structure", 1);
    EXPECT(run.all_proposed());

    run.other_errors.emplace_back("line\n\"target\"");
    run.fielded.push_back({"x", 3, 15.8});
    run.other_errors.emplace_back("\xc3\xa9\xe9");
    json::Json result;
    EXPECT(json::Json::parse(run.json(true, 100), result));
    EXPECT(result.at("schema") && result.at("schema")->as_string() == "alamo.skirmish");
    EXPECT(result.at("version") && result.at("version")->as_number() == 1);
    EXPECT(result.at("battle.winner") && result.at("battle.winner")->as_string() == "Side B");
    EXPECT(result.at("battle.victory") && result.at("battle.victory")->as_string() == "14");
    EXPECT(result.at("battle.frames") && result.at("battle.frames")->as_number() == 99);
    EXPECT(result.at("battle.starbase_lost") && !result.at("battle.starbase_lost")->as_bool(true));
    EXPECT(result.at("ended") && result.at("ended")->as_bool());
    EXPECT(result.at("lua_texts") && result.at("lua_texts")->items().size() == 2);
    EXPECT(result.at("lua_texts")->items()[0].as_string() == "line\n\"target\"");
    EXPECT(result.at("lua_texts")->items()[1].as_string() == "\xc3\xa9\xc3\xa9");
    EXPECT(result.at("fielded") && result.at("fielded")->items().size() == 1);
    const auto& row = result.at("fielded")->items()[0].items();
    EXPECT(row.size() == 3 && row[0].as_string() == "x" && row[1].as_number() == 3 && row[2].as_number() == 16);
    return 0;
}
