#include "../app/console.hpp"
#include "../app/battle_environment.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/log_file.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

#include <filesystem>
#include <windows.h>

using namespace alamo_game_app;
using alamo::test::g_fail;

ALAMO_TEST_MAIN("alamo_game_console_tests") {
    Console c;
#ifdef ALAMO_DEV_TOOLS
    std::vector<alamo::terrain::Environment> environments(2);
    environments[0].name = "Dawn";
    environments[1].name = "High Noon";
    std::string error;
    CHECK(alamo::game::find_environment(environments, "hIGH noon", error) == 1);
    CHECK(alamo::game::find_environment(environments, "0", error) == 0);
    CHECK(alamo::game::find_environment(environments, "1", error) == 1);
    for (const char* bad : {"2", "-1", "1x", "999999999999999", "night"}) {
        CHECK(!alamo::game::find_environment(environments, bad, error));
        CHECK(error.find(bad) != std::string::npos && error.find("0 Dawn") != std::string::npos &&
              error.find("1 High Noon") != std::string::npos);
    }
    int32_t requested = -1;
    c.command("env", "", [&](std::string_view args, std::string& reply) {
        return alamo::game::environment_command(environments, 0, args, reply, [&](int32_t index) {
            requested = index;
            return true;
        });
    }, Console::Flag::Cheat);
    CHECK(c.execute("env") && c.response().find("Active: 0 Dawn") != std::string::npos &&
          c.response().find("1 High Noon") != std::string::npos && requested == -1);
    CHECK(c.execute("env   high noon  ") && requested == 1);
    CHECK(!c.execute("env 0 extra") && c.response().find("0 Dawn") != std::string::npos && requested == 1);
    CHECK(c.execute("env 0") && requested == 0);
#endif
    bool shown = false;
    c.toggle("overlay", "Show frame times", shown);
    CHECK(c.execute("overlay on"));
    CHECK(shown);
    CHECK(!c.execute("overlay off extra"));
    CHECK(shown);
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("alamo_console_" + std::to_string(GetCurrentProcessId()) + "_" +
                                                  std::to_string(GetTickCount64()));
    {
        alamo::log::FileSession file(dir);
        alamo::log::debugf("ai", "before");
        CHECK(c.execute("log ai debug"));
        CHECK(!c.execute("log ai verbose"));
        alamo::log::debugf("ai", "after");
        alamo::log::debugf("other", "filtered");
    }
    const auto log = alamo::log::recent();
    CHECK(log.size() == 1);
    if (log.size() == 1) {
        CHECK(log[0].ends_with("[debug] ai: after"));
        CHECK(alamo::test::read_file(fs::directory_iterator(dir)->path()) == log[0] + "\n");
    }
    fs::remove_all(dir);
    CHECK(c.execute("help"));
    CHECK(c.response().find("overlay") != std::string::npos);
    CHECK(c.response().find("Show frame times") != std::string::npos);
    alamo::ui::InputFrame frame;
    auto press = [&](uint32_t key, std::u32string chars = {}) {
        frame.keys_pressed.set(key);
        frame.keys_down.set(key);
        c.input(frame, chars);
        CHECK(chars.empty());
        CHECK(frame.keys_pressed == alamo::ui::KeySet{});
        CHECK(frame.keys_down == alamo::ui::KeySet{});
    };
    press(0xc0, U"`");
    CHECK(c.open());
    press(9);
    CHECK(c.response().find("log  <channel>") != std::string::npos);
    CHECK(c.response().find("overlay  Show frame times") != std::string::npos);
    press('O', U"ove");
    press(9);
    CHECK(c.line() == "overlay");
    press(13, U" off");
    CHECK(!shown);
    press(0x26);
    CHECK(c.line() == "overlay off");
    frame.keys_down.set('W');
    press(0x1b);
    frame.keys_down.set('W');
    std::u32string empty;
    c.input(frame, empty);
    CHECK(!frame.keys_down.test('W'));
    c.input(frame, empty);
    frame.keys_down.set('W');
    c.input(frame, empty);
    CHECK(frame.keys_down.test('W'));
    CHECK(!c.open());
    return g_fail ? 1 : 0;
}
