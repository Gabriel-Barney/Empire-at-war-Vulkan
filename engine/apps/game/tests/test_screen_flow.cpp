// the screen rule table without a window or a GPU (screen_flow.hpp).
#include <cstdio>
#include <cstring>
#include <utility>

#include "alamo/game/screen_flow.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/game/battle_transition.hpp"
#ifdef ALAMO_GAME_HAVE_UI
#include "alamo/game/script_driver.hpp"
#endif
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include "alamo/game/menu_state.hpp"
#endif

using namespace alamo_game_app;
using ::alamo::test::g_fail;

namespace {

constexpr Screen kScreens[] = {Screen::Menu, Screen::SessionLoad, Screen::Galactic, Screen::BattleLoad,
                               Screen::Battle, Screen::Quit, Screen::Movie};
constexpr ScreenEvent kEvents[] = {ScreenEvent::IntroMovies,   ScreenEvent::MainMenu,    ScreenEvent::CampaignStarted,
                                   ScreenEvent::SkirmishStarted, ScreenEvent::BattleLoading, ScreenEvent::BattleShown,
                                   ScreenEvent::LoadScreenDone,  ScreenEvent::BattleOver,  ScreenEvent::Quit};

void table() {
    for (const Screen s : kScreens) {
        CHECK(std::strcmp(screen_name(s), "?") != 0);
        for (const ScreenEvent e : kEvents) {
            CHECK(std::strcmp(screen_event_name(e), "?") != 0);
            const auto to = ScreenFlow::next(s, e);
            if (s == Screen::Quit) {
                CHECK(!to);  // final
            } else if (e == ScreenEvent::LoadScreenDone) {
                CHECK(s == Screen::BattleLoad ? to == Screen::Battle : !to);
            } else {
                CHECK(to.has_value());
            }
        }
    }
    CHECK(ScreenFlow::next(Screen::Battle, ScreenEvent::BattleOver) == Screen::Galactic);
    CHECK(ScreenFlow::next(Screen::Menu, ScreenEvent::SkirmishStarted) == Screen::SessionLoad);
    CHECK(ScreenFlow::next(Screen::Menu, ScreenEvent::IntroMovies) == Screen::Movie);
}

// A campaign: menu -> galaxy -> load screen -> battle -> galaxy -> quit to menu -> exit; a stray Begin and anything
// after the exit are refused and leave the screen.
void campaign_run() {
    ScreenFlow f;
    CHECK(f.screen() == Screen::Menu && !f.world() && f.history().empty());
    CHECK(f.on(ScreenEvent::CampaignStarted) && f.world());
    CHECK(!f.on(ScreenEvent::LoadScreenDone) && f.screen() == Screen::Galactic && f.refused() == 1);
    CHECK(f.on(ScreenEvent::BattleLoading) && f.screen() == Screen::BattleLoad && !f.world());
    CHECK(f.on(ScreenEvent::LoadScreenDone) && f.screen() == Screen::Battle && f.world());
    CHECK(f.on(ScreenEvent::BattleOver) && f.screen() == Screen::Galactic);
    CHECK(f.on(ScreenEvent::MainMenu) && f.on(ScreenEvent::Quit) && f.screen() == Screen::Quit);
    CHECK(!f.on(ScreenEvent::MainMenu) && f.screen() == Screen::Quit && f.refused() == 2);
    CHECK(f.history().size() == 6 && f.history().front().from == Screen::Menu && f.history().front().event == ScreenEvent::CampaignStarted &&
          f.history().back().to == Screen::Quit);
    ScreenFlow g;
    for (size_t i = 0; i < ScreenFlow::kHistory + 6; ++i) CHECK(g.on(i % 2 ? ScreenEvent::MainMenu : ScreenEvent::IntroMovies));
    CHECK(g.history().size() == ScreenFlow::kHistory && g.history().back().to == Screen::Menu);
}

}  // namespace

namespace {
using Transition = alamo::game::BattleTransition;

struct FakeBattleHost : Transition::View, Transition::Dolly {
    int starts = 0, stops = 0, loads = 0;
    bool arrived = false, loading = false;
    std::string mission;
    bool start_battle_dolly(alamo::PlanetIndex) override { return true; }
    bool dolly_done() override { return arrived; }
    void end_battle_dolly() override {}
    bool open_battle_load(alamo::PlanetIndex, bool, std::string_view mission_map) override {
        ++loads;
        mission = mission_map;
        loading = true;
        return true;
    }
    bool reveal_battle() override { return std::exchange(loading, false); }
    void start_battle_view() override { ++starts; }
    void stop_battle_view() override { ++stops; loading = false; }
};

void transitions() {
    Transition t;
    FakeBattleHost host;
    t.open_prompt();
    CHECK(t.answer(false) == Transition::Choice::Fight);
    t.fight(host, host, 3, true);
    CHECK(t.zooming() && host.loads == 0);
    host.arrived = true;
    t.step(host, host);
    CHECK(!t.zooming() && host.loads == 1);
    t.load_opened(4);
    CHECK(t.intro() && !t.stale(34) && t.stale(35));
    CHECK(t.begin(host, 3, true, {}, host.loading) && host.loads == 1);
    CHECK(!t.load_begin(host));
    t.present(true);
    t.start_pending(host);
    t.start_pending(host);
    CHECK(host.starts == 1 && !t.pending() && t.load_begin(host));
    CHECK(t.finish(host, Transition::Mode::Campaign, false) == Transition::End::Campaign && host.stops == 1);
    t.summary(true, false);
    CHECK(t.end_open() && !t.continue_game() && !t.end_open());

    t.open_prompt();
    CHECK(t.answer(true) == Transition::Choice::AutoResolve);
    t.auto_started(4);
    CHECK(!t.auto_result(3, true) && !t.auto_result(4, false) && t.auto_result(4, true));
    t.summary(true, true);
    CHECK(t.continue_game() && !t.end_open() && host.starts == 1);

    t.open_prompt();
    t.prompt.linked = true;
    CHECK(t.answer(true) == Transition::Choice::Linked);
    Transition::Start linked;
    linked.linked = linked.presentation_a = linked.presentation_b = true;
    linked.map = "linked.ted";
    CHECK(t.story_start(linked, 7).input_block);
    CHECK(!t.take_story(7, false));
    CHECK(t.begin(host, 4, false, linked, false) && host.mission == "linked.ted");  // 0x28f590 -> 0x8dc40
    t.load_opened(9);
    t.present(false);
    CHECK(t.intro());
    t.present(false);
    t.start_pending(host);
    CHECK(t.load_begin(host));
    const auto story = t.take_story(7, true);
    CHECK(story && story->fade && !t.take_story(7, true));
    CHECK(t.finish(host, Transition::Mode::Campaign, true) == Transition::End::Skip && host.starts == 2);

    Transition::Start scripted;
    scripted.story_map = true;
    scripted.map = "scripted.ted";
    host.open_battle_load(4, false, {});  // the Fight answer's, before the story named the map
    CHECK(t.begin(host, 4, false, scripted, host.loading) && host.mission == "scripted.ted");
    t.load_opened(10);
    t.present(false);
    t.present(false);
    t.start_pending(host);
    CHECK(t.load_begin(host) && t.finish(host, Transition::Mode::Campaign, false) == Transition::End::Campaign);

    // #2286 (0x52d10): [AutoSave] is a battle at its start. It takes the load screen a new battle takes, the Mission pair only
    // for a linked battle's map, and waits for Begin.
    linked.from_save = true;
    CHECK(!t.story_start(linked, 8).input_block);
    linked.autosave = true;
    linked.map = "example.ted";
    CHECK(t.begin(host, 4, false, linked, false) && host.mission == "example.ted");
    t.load_opened(11);
    for (int i = 0; i < 30; ++i) t.present(true);
    t.start_pending(host);
    CHECK(host.starts == 4 && t.load_begin(host) && t.finish(host, Transition::Mode::Skirmish, false) == Transition::End::Skirmish);
    Transition::Start loaded;
    loaded.from_save = loaded.autosave = true;
    loaded.map = "example.ted";
    const int loads = host.loads;
    CHECK(t.begin(host, 4, true, loaded, false) && host.loads == loads + 1 && host.mission.empty() && host.starts == 4);
    (void)t.finish(host, Transition::Mode::Campaign, false);
    // Any other battle save is the running battle: no load screen, no Begin.
    loaded.autosave = false;
    CHECK(!t.begin(host, 4, true, loaded, false) && host.loads == loads + 1 && host.starts == 5 && !t.pending());
    (void)t.finish(host, Transition::Mode::Campaign, false);
}

// The published panels trail the player's answer in dedicated play (the panels before the answer come once more).
void battle_prompts() {
    using namespace alamo;
    const auto log_of = [](size_t n) { return std::vector<galactic::ConflictLogEntry>(n); };
    Transition t;
    render::GalacticAdvisorPromptSnap a;
    CHECK(!t.prompt_due(a));
    a.prompt.pending = true;
    a.prompt.planet = 4;
    a.prompt.attacker = 0;
    a.prompt.defender = 1;
    const auto open = [&] {
        t.prompt = {};
        t.prompt.linked = a.prompt.linked;
        t.open_prompt();
    };
    CHECK(t.prompt_due(a));
    open();
    CHECK(!t.prompt_due(a) && t.choosing());
    CHECK(t.answer(true) == Transition::Choice::AutoResolve);
    t.answer_sent(12);
    CHECK(!t.prompt_due(a) && !t.choosing());  // the old panels once more
    game::AdmissionAck ack;
    ack.stage = game::AckStage::Refused;
    ack.id = 11;
    t.on_ack(ack);
    CHECK(!t.prompt_due(a));  // another request's refusal
    ack.id = 12;
    t.on_ack(ack);
    CHECK(t.prompt_due(a));  // the answer was refused: asked again
    open();
    CHECK(t.answer(false) == Transition::Choice::Fight);
    t.answer_sent(13);
    a.conflict_log = log_of(1);
    CHECK(t.prompt_due(a));  // the next conflict, at the same planet
    open();
    a.prompt = {};
    CHECK(!t.prompt_due(a) && !t.choosing());  // the conflict went away
    a.prompt.pending = a.prompt.linked = a.linked_banner_up = true;
    a.prompt.planet = 2;
    CHECK(t.prompt_due(a));
    open();
    CHECK(!t.prompt_due(a) && t.choosing() && t.answer(false) == Transition::Choice::Linked);
    t.answer_sent(14);
    CHECK(!t.prompt_due(a));
    a.prompt = {};  // answered: the banner stays up until the battle starts, but asks nothing
    CHECK(!t.prompt_due(a));

    CHECK(t.new_results(log_of(3)).empty());  // a loaded save's old battles
    CHECK(t.new_results(log_of(3)).empty() && t.new_results(log_of(5)).size() == 2 && t.new_results(log_of(5)).empty());
}
}  // namespace

#ifdef ALAMO_GAME_HAVE_UI
static void script_driver() {
    struct Host {
        int summaries = 0;
        bool story = true;
        bool story_open() const { return story; }
        void close_story() { story = false; }
        void open_story_summary() { ++summaries; }
    } host;
    using Driver = alamo::game::ScriptDriver<Host>;
    using Frame = alamo::ui::InputFrame;
    Driver driver;
    Frame input;
    driver.control.notes.push_back("startup");
    driver.start({alamo::game::story_summary_step<Host>(),
                  {"wait", [](Host& h, Frame&) { return !h.story; }}});
    CHECK(driver.control.notes.size() == 1);
    driver.control.hold_sim = driver.control.hold_release = true;
    CHECK(driver.step(host, input) == Driver::Result::Waiting);
    CHECK(host.summaries == 0 && !driver.control.hold_sim);
    CHECK(driver.step(host, input) == Driver::Result::Waiting && host.summaries == 1);
    CHECK(driver.step(host, input) == Driver::Result::Waiting);
    CHECK(driver.step(host, input) == Driver::Result::Completed && driver.index() == 1);
    for (int i = 0; i < 30; ++i) CHECK(driver.step(host, input) == Driver::Result::Waiting);
    CHECK(host.story && !driver.done());
    CHECK(driver.step(host, input) == Driver::Result::Completed);
    CHECK(!host.story && driver.done() && host.summaries == 1);
    driver.start({{"story", [](Host&, Frame&) { return false; }, 1}});
    host.story = true;
    CHECK(driver.step(host, input) == Driver::Result::Waiting);
    CHECK(driver.step(host, input) == Driver::Result::Timeout);
    CHECK(driver.control.failed && host.story);
    driver.control.script_hold = true;
    driver.control.smoke_ok = false;
    driver.control.shot_path = "previous.png";
    driver.start({alamo::game::story_summary_step<Host>()});
    CHECK(!driver.control.failed && driver.control.smoke_ok && !driver.control.script_hold);
    CHECK(driver.control.shot_path.empty() && driver.step_frames() == 0);
}

#endif

#ifdef ALAMO_GAME_HAVE_CONTROLS
static void deferred_load() {
    alamo::game::MenuState menu;
    alamo::ui::MenuAction load;
    load.kind = alamo::ui::MenuAction::Kind::LoadGame;
    load.save = "quick";
    CHECK(menu.defer(load));
    load.save = "battle";
    CHECK(menu.defer(load));
    int calls = 0;
    auto replay = [&](const alamo::ui::MenuAction& action) {
        ++calls;
        CHECK(action.save == "battle" && !menu.defer(action));
    };
    menu.run_pending(replay);
    menu.run_pending(replay);
    CHECK(calls == 1 && menu.defer(load));
    menu.saves.entered("battle.alsv", true);
    CHECK(menu.saves.loaded_path == "battle.alsv" && menu.saves.loaded == 1);
    menu.saves.entered({}, false);
    CHECK(menu.saves.loaded_path.empty() && menu.saves.loaded == 1);
}
#endif

ALAMO_TEST_MAIN("alamo_game_screen_flow_tests") {
#ifdef ALAMO_GAME_HAVE_CONTROLS
    deferred_load();
#endif
#ifdef ALAMO_GAME_HAVE_UI
    script_driver();
#endif
    transitions();
    battle_prompts();
    table();
    campaign_run();
    return ::alamo::test::report("alamo_game_screen_flow_tests");
}
