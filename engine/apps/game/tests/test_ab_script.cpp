#include "../src/ab_script.hpp"
#include "../src/script_steps.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo_game_app;
using ::alamo::test::g_fail;

ALAMO_TEST_MAIN("alamo_game_ab_script_tests") {
    std::string error;
    const auto steps = script::parse_ab_script(R"({
        "schema":"alamo.ab-script", "version":1, "scenario":"menu",
        "steps":[{"action":"menu_wait"}, {"action":"shot","label":"menu"}]
    })", error);
    CHECK(error.empty());
    CHECK(steps.size() == 2);
    if (steps.size() == 2) {
        CHECK(steps[0].name.find("menu_wait") != std::string::npos);
        CHECK(steps[1].name.find("menu_port.png") != std::string::npos);
    }
    auto reject = [&](std::string_view doc, std::string_view why) {
        CHECK(script::parse_ab_script(doc, error).empty());
        CHECK(error.find(why) != std::string::npos);
    };
    reject("{", "JSON offset");
    reject("{}", "schema");
    reject(R"({"schema":"alamo.ab-script","version":2,"steps":[]})", "version");
    reject(R"({"schema":"alamo.ab-script","version":1})", "steps");
    reject(R"({"schema":"alamo.ab-script","version":1,"steps":{}})", "steps");
    reject(R"({"schema":"alamo.ab-script","version":1,"steps":[{"action":"menu_wait"}]})", "shot");
    auto bad_step = [&](std::string_view step, std::string_view why) {
        reject(R"({"schema":"alamo.ab-script","version":1,"steps":[{"action":"shot","label":"A"},)"
               + std::string(step) + "]}", why);
    };
    bad_step(R"({"action":"typo"})", "step 1 (typo)");
    bad_step(R"({"action":"menu_wait","typo":1})", "typo");
    bad_step(R"({"action":"return_to_menu","typo":1})", "typo");
    bad_step(R"({"action":"menu_wait","timeout_seconds":0})", "timeout_seconds");
    bad_step(R"({"action":"shot","label":"../outside"})", "label");
    bad_step(R"({"action":"shot","label":"a"})", "duplicate");
    bad_step(R"({"action":"shot","label":21})", "label");
    bad_step(R"({"action":"start_skirmish","map":"Arena","env":-1})", "env");
    bad_step(R"({"action":"start_campaign","campaign":"X","set":"Y"})", "exactly one");
    bad_step(R"({"action":"start_campaign","set":"X","difficulty":3})", "difficulty");
    bad_step(R"({"action":"wait_ticks","ticks":1.25})", "ticks");
    bad_step(R"({"action":"wait_seconds","seconds":"1"})", "seconds");
    bad_step(R"({"action":"wait_screen","screen":"unknown"})", "screen must");
    const auto sessions = script::parse_ab_script(R"({
        "schema":"alamo.ab-script", "version":1, "steps":[
            {"action":"load_save","path":"save.alsv"},
            {"action":"start_campaign","set":"Trial","faction":"Team1","difficulty":0},
            {"action":"start_campaign","campaign":"TrialA"},
            {"action":"start_skirmish","map":"Arena","human":"Team1","ai":"Team2","difficulty":2,"credits":500,"env":0},
            {"action":"start_skirmish","map":"Arena","env":"Morning"},
            {"action":"wait_screen","screen":"battle","timeout_seconds":30},
            {"action":"wait_seconds","seconds":0.2},
            {"action":"wait_ticks","ticks":150},
            {"action":"shot","label":"after"}
        ]})", error);
    CHECK(error.empty());
    CHECK(sessions.size() == 9);
    for (const auto& step : sessions) CHECK(step.timeout_frames == UINT32_MAX);
    bad_step(R"({"action":"click_control","dialog":"D"})", "control must");
    bad_step(R"({"action":"select_row","dialog":"D","control":"C","row":-1})", "row must");
    bad_step(R"({"action":"key","vk":256})", "vk");
    bad_step(R"({"action":"set_camera","x":1,"y":2,"distance":-2})", "distance");
    bad_step(R"({"action":"focus_unit","type":"Scout","id":3})", "exactly one");
    bad_step(R"({"action":"focus_planet","id":3,"distance":300})", "unknown field distance");
    bad_step(R"({"action":"click_unit"})", "exactly one");
    bad_step(R"({"action":"hotkey","name":"NoSuchKey"})", "unknown hotkey");
    bad_step(R"({"action":"galactic_attack","target":"Arena"})", "unknown field target");
    const auto input = script::parse_ab_script(R"({
        "schema":"alamo.ab-script", "version":1, "steps":[
            {"action":"click_control","dialog":"D","control":"C"},
            {"action":"select_row","dialog":"D","control":"L","row":0},
            {"action":"click_hud","component":"button"},
            {"action":"key","vk":27},
            {"action":"console","command":"env"},
            {"action":"set_camera","x":10,"y":2,"z":1,"yaw":35,"pitch":60,"distance":250,"fov":45},
            {"action":"focus_planet","id":12},
            {"action":"focus_unit","type":"Scout","distance":300},
            {"action":"hover_hud","component":"command"},
            {"action":"return_to_menu"},
            {"action":"click_unit","type":"Scout"},
            {"action":"hotkey","name":"SelectAll"},
            {"action":"log_battle"},
            {"action":"galactic_attack","unit":"Scout","planet":"Arena"},
            {"action":"galactic_attack"},
            {"action":"fight_battle"},
            {"action":"shot","label":"tooltip"}
        ]})", error);
    CHECK(error.empty());
    CHECK(input.size() == 17);
    // step_shot bounds settle waiting with a wall clock rather than a raw frame count.
    CHECK(script::step_shot("settled.png").timeout_frames == UINT32_MAX);
    return ::alamo::test::report("alamo_game_ab_script_tests");
}
