// alamo_game_story_present_tests (data-free): StoryPresenter (story_present.hpp), the host side of the story presentation
// rewards (legacy docs/re/STORY_PRESENTATION_REWARDS.md). One block per spec section.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <string>
#include <utility>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/recording.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"

#include "alamo/data/xml.hpp"
#include "alamo/game/advisor_playback.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/media_gate.hpp"
#include "alamo/game/sim_gate.hpp"
#include "alamo/game/story_feedback.hpp"
#include "alamo/game/story_playback.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/jobs/job_system.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_model.hpp"
#endif
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/story_rewards.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/support.hpp"
#include "campaign_special_cases_1938.hpp"

using namespace alamo;

namespace {

using P = std::vector<std::string>;

game::StoryPresenter make() {
    game::StoryPresenter s;
    game::StoryPresenter::Hooks h;
    h.text = [](std::string_view id) -> std::u32string {
        if (id == "TEXT_MISSING") return {};
        std::u32string r = U"<";
        for (const char c : id) r.push_back(static_cast<char32_t>(c));
        return r + U">";
    };
    h.type_name = [](std::string_view t) -> std::u32string { return t == "X_WING" ? U"X-wing" : U""; };
    s.set_hooks(h);
    return s;
}

void text_test() {
    alamo::test::section("SCREEN_TEXT lines (1.1)");
    game::StoryPresenter s = make();
    CHECK(s.on_reward("SCREEN_TEXT", P{"TEXT_A", "10", "", "", "", "", "Hint"}, 1.0, 0));
    CHECK(s.lines().size() == 1);
    const game::StoryTextLine l = s.lines()[0];
    CHECK(l.id == "TEXT_A" && l.text == U"<TEXT_A>");
    CHECK(l.channel == game::StoryTextChannel::Hint && l.color == (game::StoryColor{0, 193, 91, 255}));
    CHECK(l.seconds == 10.0 && !l.persistent && l.typewriter);
    CHECK(s.lines(10.9).size() == 1 && s.lines(11.0).empty());  // expires at start + seconds
    // A repeated id never stacks.
    s.on_reward("SCREEN_TEXT", P{"TEXT_A", "5", "", "", "", "", "Task"}, 2.0, 0);
    CHECK(s.lines().size() == 1 && s.lines()[0].channel == game::StoryTextChannel::Task && s.lines()[0].start == 2.0);
    CHECK(s.lines()[0].color == (game::StoryColor{109, 247, 255, 255}));
    // -1 = persistent; the typewriter flag P5 = 0 shows at once; P6 overrides the colour; P2 default 5 s.
    s.on_reward("SCREEN_TEXT", P{"TEXT_B", "-1", "", "", "0", "1,2,3", "System"}, 3.0, 0);
    s.on_reward("SCREEN_TEXT", P{"TEXT_C"}, 3.0, 0);
    CHECK(s.lines().size() == 3);
    CHECK(s.lines()[1].persistent && !s.lines()[1].typewriter && s.lines()[1].color == (game::StoryColor{1, 2, 3, 255}));
    CHECK(s.lines()[1].revealed(3.0) == s.lines()[1].text.size());
    CHECK(s.lines()[2].seconds == 5.0 && s.lines()[2].channel == game::StoryTextChannel::Subtitle);
    CHECK(s.lines()[2].revealed(3.0) == 0 && s.lines()[2].revealed(4.0) > 0);
    {  // mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "GameConstants.Text_Reveal_Rate"): elapsed seconds x the rate
        game::StoryTextLine tl;
        tl.text = U"abcdefghijklmnopqrstuvwxyz";
        tl.start = 10.0;
        CHECK(tl.revealed(10.125, 80.0) == 10 && tl.revealed(10.125) == 15 && tl.revealed(20.0, 80.0) == 26);
    }
    s.update(100.0, false);  // the persistent line stays, the timed ones go
    CHECK(s.lines().size() == 1 && s.lines()[0].id == "TEXT_B");
    // P4 given = remove every line with that id.
    s.on_reward("SCREEN_TEXT", P{"TEXT_B", "", "", "remove"}, 101.0, 0);
    CHECK(s.lines().empty());
    // #1476: P6 also accepts space-separated RGB triples ("r g b", used by TR StoryUtil.lua).
    s.on_reward("SCREEN_TEXT", P{"TEXT_A", "5", "", "", "0", "255 150 0", ""}, 102.0, 0);
    CHECK(s.lines().size() == 1 && s.lines()[0].color == (game::StoryColor{255, 150, 0, 255}));
    s.on_reward("SCREEN_TEXT", P{"TEXT_A", "", "", "remove"}, 102.0, 0);
    CHECK(s.lines().empty());
    // No id: nothing. Missing text: the id itself [L].
    s.on_reward("SCREEN_TEXT", P{""}, 0.0, 0);
    CHECK(s.lines().empty());
    s.on_reward("SCREEN_TEXT", P{"TEXT_MISSING"}, 0.0, 0);
    CHECK(s.lines().size() == 1 && s.lines()[0].text == U"TEXT_MISSING");
    // P3: the type's display name replaces %s in the text.
    game::StoryPresenter f;
    game::StoryPresenter::Hooks h;
    h.text = [](std::string_view) { return std::u32string(U"Build an %s now"); };
    h.type_name = [](std::string_view) { return std::u32string(U"X-wing"); };
    f.set_hooks(h);
    f.on_reward("SCREEN_TEXT", P{"TEXT_F", "5", "X_WING"}, 0.0, 0);
    CHECK(f.lines().size() == 1 && f.lines()[0].text == U"Build an X-wing now");
    // 1.1: a HINT-channel line plays GUI_Text_Hint_SFX once when added.
    CHECK(f.take_text_hint_sounds() == 0);
    f.on_reward("SCREEN_TEXT", P{"TEXT_H", "5", "", "", "", "", "HINT"}, 0.0, 0);
    CHECK(f.take_text_hint_sounds() == 1 && f.take_text_hint_sounds() == 0);
    // Remove_All_Text clears them.
    s.remove_all_text();
    CHECK(s.lines().empty());
    // An unknown channel is a subtitle: hidden with the option off; the named channels always show.
    s.config().subtitles = false;
    s.on_reward("SCREEN_TEXT", P{"TEXT_D", "5", "", "", "", "", ""}, 0.0, 0);
    CHECK(s.lines().empty());
    s.on_reward("SCREEN_TEXT", P{"TEXT_D", "5", "", "", "", "", "task"}, 0.0, 0);
    CHECK(s.lines().size() == 1);
    // MULTIMEDIA's text part is a SCREEN_TEXT (1.3).
    s.remove_all_text();
    s.on_reward("MULTIMEDIA", P{"TEXT_M", "-1", "", "", "", "", "Hint", "SPEECH_EVT", "Han_Loop", "1"}, 0.0, 0);
    CHECK(s.lines().size() == 1 && s.lines()[0].persistent);
    // Unknown rewards are not handled.
    CHECK(!s.on_reward("CREDITS", P{"100"}, 0.0, 0));
}

void pointer_test() {
    alamo::test::section("flash rewards, arrow slots, HIDE_TUTORIAL_CURSOR (3)");
    game::StoryPresenter s = make();
    s.on_reward("FLASH_GUI", P{"b_zoom", "CLICK_ZOOM"}, 1.0, 0);
    CHECK(s.arrows().size() == 1 && s.arrows()[0].label == "CLICK_ZOOM" && s.arrows()[0].target == "b_zoom");
    CHECK(s.component_flashing("b_zoom", 1.0) && s.component_flashing("b_zoom", 2.4) && !s.component_flashing("b_zoom", 2.5));
    s.on_reward("FLASH_PLANET_GUI", P{"Kashyyyk", "FLASH_TROOPS", "1", "Kashyyyk_GUI_Flash", "True"}, 1.0, 0);
    CHECK(s.arrows().size() == 2 && s.arrows()[1].kind == game::StoryArrow::Kind::Planet && s.arrows()[1].region == "FLASH_TROOPS" &&
          s.arrows()[1].sub == 1 && s.arrows()[1].has_pointer);
    s.on_reward("FLASH_PLANET_GUI", P{"Ilum", "FLASH_PLANET"}, 1.0, 0);
    CHECK(s.arrows().size() == 3 && !s.arrows()[2].has_pointer && s.arrows()[2].label.empty());
    CHECK(s.object_flashes().size() == 1 && s.object_flashes()[0].type_name == "Kashyyyk");  // TROOPS flashes the planet; PLANET is the arrow alone
    s.on_reward("FLASH_FLEET_WITH_UNIT", P{"Han_Solo", "Han_Solo_Team_Flash"}, 1.0, 0);
    s.on_reward("FLASH_SPECIAL_ABILITY", P{"STEALTH", "flash_stealh_buttons"}, 1.0, 0);
    s.on_reward("FLASH_PRODUCTION_CHOICE", P{"Probe_Droid_Team", "Flash_Probe_Droid"}, 1.0, 0);
    CHECK(s.arrows().size() == 6);
    CHECK(s.arrows()[3].kind == game::StoryArrow::Kind::Fleet && s.arrows()[4].kind == game::StoryArrow::Kind::Ability &&
          s.arrows()[5].kind == game::StoryArrow::Kind::Production);
    // The label is only a name: hide the first slot with it (case-sensitive); an empty P1 hides the first unlabeled slot.
    s.on_reward("HIDE_TUTORIAL_CURSOR", P{"han_solo_team_flash"}, 2.0, 0);
    CHECK(s.arrows().size() == 6);
    s.on_reward("HIDE_TUTORIAL_CURSOR", P{"Han_Solo_Team_Flash"}, 2.0, 0);
    CHECK(s.arrows().size() == 5);
    s.on_reward("HIDE_TUTORIAL_CURSOR", P{}, 2.0, 0);
    CHECK(s.arrows().size() == 4 && s.arrows()[2].kind == game::StoryArrow::Kind::Ability);  // the Ilum slot (no label) went
    // Ten slots: an eleventh request gets no arrow (the flash still happens).
    game::StoryPresenter t = make();
    for (int i = 0; i < 12; ++i) t.on_reward("FLASH_GUI", P{"c" + std::to_string(i), "L"}, 0.0, 0);
    CHECK(t.arrows().size() == game::kArrowSlots && t.flashes().size() == 12);
    t.update(1.6, false);  // the flashes ran out; the arrows stay until hidden
    CHECK(t.flashes().empty() && t.arrows().size() == game::kArrowSlots);
    // FORCE_CLICK_GUI queues the component clicks.
    t.on_reward("FORCE_CLICK_GUI", P{"b_planet_tab"}, 0.0, 0);
    CHECK(t.take_forced_clicks() == std::vector<std::string>{"b_planet_tab"} && t.take_forced_clicks().empty());
    // HIGHLIGHT_OBJECT: on / off by type; P3 adds / removes a numeric pointer.
    game::StoryPresenter h = make();
    h.on_reward("HIGHLIGHT_OBJECT", P{"STORY_TRIGGER_ZONE_01", "1", "2"}, 0.0, 2);
    CHECK(h.highlights().size() == 1 && h.pointers().size() == 1 && h.pointers()[0].id == 2);
    h.on_reward("HIGHLIGHT_OBJECT", P{"story_trigger_zone_01", "1"}, 0.0, 2);  // same object again: one highlight
    CHECK(h.highlights().size() == 1);
    h.on_reward("HIGHLIGHT_OBJECT", P{"STORY_TRIGGER_ZONE_01", "0", "2"}, 0.0, 2);
    CHECK(h.highlights().empty() && h.pointers().empty());
    // Lua Highlight / Highlight_Small by object id.
    h.lua_highlight(7, true, false, 250.0f);
    h.lua_highlight(7, true, true, -100.0f);
    CHECK(h.highlights().size() == 2);
    h.lua_highlight(7, false, false, 0.0f);
    CHECK(h.highlights().size() == 1 && h.highlights()[0].small && h.highlights()[0].z_offset == -100.0f);
    // FLASH_PLANET / FLASH_ADVANCED_MAP_OBJECT flash an object type.
    h.on_reward("FLASH_PLANET", P{"Ilum"}, 1.0, 0);
    h.on_reward("FLASH_ADVANCED_MAP_OBJECT", P{"Ground_Ion_Cannon"}, 1.0, 0);
    CHECK(h.object_flashes().size() == 1 && h.map_flashes().size() == 1);
    h.update(10.0, false);
    CHECK(h.object_flashes().empty() && h.map_flashes().empty());
}

// mcx4 t14 / t15 (legacy docs/re/STORY_PRESENTATION_REWARDS.md §1.1): the screen-text channel colours come from GameConstants
// Hint_Text_Color / System_Text_Color / Task_Text_Color / Speech_Text_Color ("r g b", alpha 255); a short value keeps
// the default.
// ledger: verifies GameConstants.Hint_Text_Color
// ledger: verifies GameConstants.System_Text_Color
// ledger: verifies GameConstants.Task_Text_Color
// ledger: verifies GameConstants.Speech_Text_Color
// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "GameConstants.CB_Flash_Count"): a flash run by count, no arrow.
void count_flash_test() {
    alamo::test::section("count-run component flash (CB_Flash_Count)");
    game::StoryPresenter s = make();
    s.flash_component("b_reinforcement", 4, 1.0);  // FoC CB_Flash_Count 4: 4 x 0.5 s
    CHECK(s.arrows().empty() && s.component_flashing("b_reinforcement", 2.9) && !s.component_flashing("b_reinforcement", 3.0));
    s.flash_component("b_reinforcement", 0, 5.0);
    CHECK(!s.component_flashing("b_reinforcement", 5.0));
}

void colors_test() {
    alamo::test::section("text colours (1.1)");
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(
        "<GameConstants><Hint_Text_Color>1 2 3</Hint_Text_Color><System_Text_Color>4, 5, 6, 7</System_Text_Color>"
        "<Task_Text_Color>8 9</Task_Text_Color><Speech_Text_Color> 10 11 12 </Speech_Text_Color></GameConstants>"));
    game::StoryPresenter::Colors c;
    game::load_story_colors(doc.root(), c);
    CHECK((c.hint == game::StoryColor{1, 2, 3, 255}) && (c.system == game::StoryColor{4, 5, 6, 7}));
    CHECK((c.task == game::StoryColor{109, 247, 255, 255}) && (c.speech == game::StoryColor{10, 11, 12, 255}));
}

void lock_test() {
    alamo::test::section("control, camera and mode rewards (5)");
    game::StoryPresenter s = make();
    CHECK(!s.controls_locked() && s.objectives_shown() && !s.command_bar_hidden());
    s.on_reward("LOCK_CONTROLS", P{"1"}, 0.0, 0);
    CHECK(s.controls_locked());
    s.on_reward("LOCK_CONTROLS", P{}, 0.0, 0);  // no P1: unchanged
    CHECK(s.controls_locked());
    s.on_reward("LOCK_CONTROLS", P{"0"}, 0.0, 0);
    CHECK(!s.controls_locked());
    s.on_reward("LOCK_CONTROLS", P{"1"}, 0.0, 2);
    s.unlock_controls();  // a battle ends with its lock on: the map is not locked
    CHECK(!s.controls_locked());
    s.on_reward("SCROLL_LOCK", P{"1"}, 0.0, 0);
    s.on_reward("LOCK_PLANET_SELECTION", P{"1"}, 0.0, 0);
    CHECK(s.scroll_locked() && s.planet_selection_locked());
    s.on_reward("SCROLL_LOCK", P{"0"}, 0.0, 0);
    CHECK(!s.scroll_locked());
    s.on_reward("ENABLE_OBJECTIVE_DISPLAY", P{"0"}, 0.0, 0);
    CHECK(!s.objectives_shown());
    s.on_reward("ENABLE_OBJECTIVE_DISPLAY", P{}, 0.0, 0);  // P1 defaults to 1
    CHECK(s.objectives_shown());
    // SHOW_COMMAND_BAR keeps a hide counter in a battle (mode 2): nested hides need matching shows.
    s.on_reward("SHOW_COMMAND_BAR", P{"0"}, 0.0, 2);
    s.on_reward("SHOW_COMMAND_BAR", P{"0"}, 0.0, 2);
    s.on_reward("SHOW_COMMAND_BAR", P{"1"}, 0.0, 2);
    CHECK(s.command_bar_hidden());
    s.on_reward("SHOW_COMMAND_BAR", P{"1"}, 0.0, 2);
    s.on_reward("SHOW_COMMAND_BAR", P{"1"}, 0.0, 2);  // never below 0
    CHECK(!s.command_bar_hidden());
    // 5.6 galactic (mode 0): a plain show / hide, no counter.
    s.on_reward("SHOW_COMMAND_BAR", P{"0"}, 0.0, 0);
    s.on_reward("SHOW_COMMAND_BAR", P{"0"}, 0.0, 0);
    s.on_reward("SHOW_COMMAND_BAR", P{"1"}, 0.0, 0);
    CHECK(!s.command_bar_hidden());
    // 5.5: ENABLE_OBJECTIVE_DISPLAY hands its value to the host once (the objectives key's byte).
    s.on_reward("ENABLE_OBJECTIVE_DISPLAY", P{"0"}, 0.0, 0);
    CHECK(s.take_objective_display() == std::optional<bool>(false) && !s.take_objective_display());
    s.on_reward("ENABLE_OBJECTIVE_DISPLAY", P{}, 0.0, 0);
    CHECK(s.take_objective_display() == std::optional<bool>(true));
    s.on_reward("START_CINEMATIC_MODE", P{}, 0.0, 0);
    CHECK(s.cinematic_mode());
    s.on_reward("STOP_CINEMATIC_MODE", P{}, 0.0, 0);
    CHECK(!s.cinematic_mode());
    s.on_reward("DISABLE_MOVIES", P{"1"}, 0.0, 0);
    CHECK(s.movies_disabled());
    // DISABLE_RETREAT by faction (both parameters required).
    s.on_reward("DISABLE_RETREAT", P{"Rebel", "1"}, 0.0, 2);
    s.on_reward("DISABLE_RETREAT", P{"EMPIRE"}, 0.0, 2);
    CHECK(s.retreat_disabled("REBEL") && s.retreat_disabled("rebel") && !s.retreat_disabled("EMPIRE"));
    s.on_reward("DISABLE_RETREAT", P{"REBEL", "0"}, 0.0, 2);
    CHECK(!s.retreat_disabled("REBEL"));
    s.on_reward("USE_RETRY_DIALOG", P{}, 0.0, 2);
    s.on_reward("HIDE_AUTORESOLVE", P{}, 0.0, 2);
    s.on_reward("HIDE_CURSOR_ON_CLICK", P{"1"}, 0.0, 0);
    CHECK(s.retry_dialog_used() && s.hide_autoresolve() && s.hide_cursor_on_click());
    // Slots and the hologram.
    s.on_reward("SHOW_SPECIAL_SLOT", P{"NalHutta_Prologue", "CORRUPTION_SLOT", ""}, 0.0, 0);
    s.on_reward("SHOW_SMUGGLE_SLOT", P{"NalHutta"}, 0.0, 0);
    CHECK(s.slot_forced("nalhutta_prologue", "CORRUPTION") && s.slot_forced("NalHutta", "SMUGGLE") && !s.slot_forced("NalHutta", "STEAL"));
    s.on_reward("HIDE_SMUGGLE_SLOT", P{"NalHutta"}, 0.0, 0);
    s.on_reward("SHOW_SPECIAL_SLOT", P{"NalHutta_Prologue", "CORRUPTION_SLOT", "0"}, 0.0, 0);
    CHECK(!s.slot_forced("NalHutta", "SMUGGLE") && !s.slot_forced("NalHutta_Prologue", "CORRUPTION"));
    // #331 (reward 0x8c -> planet +0x2e4): on by default, off with a 0, on again with a 1 (or no flag).
    CHECK(s.corruption_hologram("Kuat") && s.corruption_hologram("Shola"));
    s.on_reward("ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", P{"Kuat", "0"}, 0.0, 0);
    CHECK(!s.corruption_hologram("KUAT") && s.corruption_hologram("Shola"));
    s.on_reward("ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", P{"Kuat", "1"}, 0.0, 0);
    CHECK(s.corruption_hologram("KUAT"));
    s.on_reward("ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", P{"Shola", "0"}, 0.0, 0);
    s.on_reward("ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", P{"Shola"}, 0.0, 0);
    CHECK(s.corruption_hologram("Shola"));
    // Camera commands and TUTORIAL_DIALOG queue for the host.
    s.on_reward("POSITION_CAMERA", P{"Bothawui", "0,-80,0"}, 0.0, 0);
    s.on_reward("SELECT_PLANET", P{"Ryloth"}, 0.0, 0);
    s.on_reward("ZOOM_IN", P{}, 0.0, 0);
    s.on_reward("PAUSE_GALACTIC_GAME", P{"0"}, 0.0, 0);
    s.on_reward("START_CINEMATIC_MODE", P{}, 0.0, 0);
    CHECK(s.cinematic_mode());
    s.on_reward("TUTORIAL_DIALOG", P{"TEXT_TUTORIAL_2_COMPLETE", "1"}, 0.0, 0);
    CHECK(!s.cinematic_mode());  // the dialog ends it
    const std::vector<game::StoryCameraCommand> cams = s.take_camera_commands();
    CHECK(cams.size() == 4 && s.take_camera_commands().empty());
    CHECK(cams[0].kind == game::StoryCameraCommand::Kind::Position && cams[0].type == "Bothawui" && cams[0].oy == -80.0f);
    CHECK(cams[1].kind == game::StoryCameraCommand::Kind::SelectPlanet && cams[1].type == "Ryloth");
    CHECK(cams[2].kind == game::StoryCameraCommand::Kind::ZoomIn && cams[3].kind == game::StoryCameraCommand::Kind::UnpauseGalactic);
    const std::vector<game::StoryTutorialDialog> dl = s.take_dialogs();
    CHECK(dl.size() == 1 && dl[0].text_id == "TEXT_TUTORIAL_2_COMPLETE" && dl[0].continue_button);
}

void advisor_test() {
    alamo::test::section("advisor hints (6)");
    game::StoryPresenter s = make();
    s.config().advisor_hint_duration = 0.1;
    s.config().advisor_hint_interval = 300.0;
    const std::vector<std::string> hints = {"TEXT_H1", "TEXT_H2"};
    s.begin_mode(0);
    CHECK(!s.tick_advisor(0, 89, hints));  // the first hint is due 90 ticks after the mode starts
    CHECK(s.tick_advisor(0, 90, hints) && s.hint_queue_size() == 1);
    CHECK(!s.tick_advisor(0, 91, hints) && !s.tick_advisor(0, 9089, hints));  // next = 90 + 30 * 300
    CHECK(s.tick_advisor(0, 9090, hints) && s.hint_queue_size() == 2);
    CHECK(s.tick_advisor(0, 9090 + 9000, hints) && s.hint_queue_size() == 3);  // the list wraps
    // 6.5: a new mode start sets only the next tick; the list position runs on (every battle does not repeat the first hint).
    {
        game::StoryPresenter t = make();
        t.begin_mode(0);
        CHECK(t.tick_advisor(0, 90, hints) && t.next_hint_index(0) == 1);
        t.begin_mode(0);
        CHECK(t.next_hint_index(0) == 1 && t.tick_advisor(0, 90, hints) && t.next_hint_index(0) == 0);
    }
    // SET_ADVISOR 0 (plot player, per mode) stops the periodic hint of that mode only.
    s.on_reward("SET_ADVISOR", P{"0"}, 0.0, 1);
    CHECK(!s.advisor_enabled(1) && s.advisor_enabled(0));
    s.begin_mode(1);
    CHECK(!s.tick_advisor(1, 100000, hints));
    // The queue shows when nothing blocks; shown for characters x duration, then fades.
    s.update(0.0, true);
    CHECK(s.shown_hint() == nullptr);
    s.update(1.0, false);
    CHECK(s.shown_hint() && s.shown_hint()->hint.text == U"<TEXT_H1>" && s.hint_queue_size() == 2);
    CHECK(s.shown_hint()->hint.sound == game::StoryHint::Sound::Hint && s.hint_started());
    const double secs = s.shown_hint()->seconds;
    CHECK(secs > 0.89 && secs < 0.91);  // 9 characters x 0.1 s
    CHECK(s.hint_alpha(1.0) == 0 && s.hint_alpha(1.0 + game::kHintFadeSeconds) == 255 && s.hint_alpha(1.0 + secs / 2 + 0.25) == 255);
    s.update(1.0 + secs + game::kHintFadeSeconds, false);  // gone, the next one shows at once
    CHECK(s.shown_hint() && s.shown_hint()->hint.text == U"<TEXT_H2>");
    // Game_Message goes to the front, white, and replaces what is up.
    s.game_message("TEXT_MSG");
    CHECK(s.shown_hint() == nullptr && s.hint_queue_size() == 2);
    s.update(5.0, false);
    CHECK(s.shown_hint() && s.shown_hint()->hint.text == U"<TEXT_MSG>" && s.shown_hint()->hint.color == (game::StoryColor{255, 255, 255, 255}));
    CHECK(s.shown_hint()->hint.sound == game::StoryHint::Sound::Urgent);
    // COMMANDBAR_MOVIE clears the hint on screen first, but not for Light_Loop (6.2).
    s.clear_shown_hint("light_loop");
    CHECK(s.shown_hint() != nullptr);
    s.clear_shown_hint("Vader_Loop");
    CHECK(s.shown_hint() == nullptr);
    // The faction's hint lists are comma / whitespace separated ids.
    const std::vector<std::string> ids = game::split_story_ids(" TEXT_A, TEXT_B\n TEXT_C ,, ");
    CHECK(ids.size() == 3 && ids[0] == "TEXT_A" && ids[2] == "TEXT_C" && game::split_story_ids("").empty());
}

// q6 t36 (legacy docs/re/Q6_T27_ELIM_END_TIMING.md "Probe answer" [H]): the galactic hint text queue as retail ran it in the q6 t33 probe.
void hint_queue_test() {
    alamo::test::section("q6 t36: hint text queue");
    game::StoryPresenter s = make();
    s.config().advisor_hint_duration = 0.1;
    // The owner setter's line: %ls planet / old / new, %d the bonus (TEXT_PLANET_CHANGED_HANDS[_BONUS] as shipped).
    const std::u32string plain = game::changed_hands_text(U"%ls: Control changed from %ls to %ls", U"Tatooine", U"Empire", U"Neutral", {});
    CHECK(plain == U"Tatooine: Control changed from Empire to Neutral" && plain.size() == 48);  // the probe's 48 characters
    const std::u32string bonus = game::changed_hands_text(U"%ls: Control changed from %ls to %ls. Credit bonus: %d", U"Tatooine",
                                                          U"Neutral", U"Empire", 900);
    CHECK(bonus == U"Tatooine: Control changed from Neutral to Empire. Credit bonus: 900" && bonus.size() == 67);
    CHECK(game::changed_hands_text(U"%s %S %ls %ls 100%% %d %x", U"a", U"b", U"c", {}) == U"a b c  100%  %x");
    // Two game texts at the back, then a Game_Message: the script's message, queued last, shows first (finding 8).
    s.queue_message(plain, game::kChangedHandsColor);
    s.queue_message(U"", game::kChangedHandsColor);  // an empty text is not queued
    CHECK(s.hint_queue_size() == 1);
    s.queue_message(bonus, game::kChangedHandsColor);
    s.game_message("TEXT_STORY_MSG");  // "<TEXT_STORY_MSG>": 16 characters
    CHECK(s.hint_queue_size() == 3 && !s.hint_up(0.0));
    // A blocking movie or pop-up holds the whole queue (finding 7).
    s.update(0.0, true);
    CHECK(s.shown_hint() == nullptr && !s.hint_up(0.0));
    s.update(10.0, false);
    CHECK(s.shown_hint() && s.shown_hint()->hint.text == U"<TEXT_STORY_MSG>" && s.hint_up(10.0) && s.hint_up(11.59) && !s.hint_up(11.61));
    // Each text stays characters x Advisor_Hint_Duration and the next follows at once: no wait for the fade-out (finding 3).
    s.update(11.61, false);
    CHECK(s.shown_hint() && s.shown_hint()->hint.text == plain && s.shown_hint()->hint.color == game::kChangedHandsColor);
    CHECK(s.shown_hint()->hint.sound == game::StoryHint::Sound::Message && s.hint_queue_size() == 1);
    s.update(11.61 + 4.81, false);
    CHECK(s.shown_hint() && s.shown_hint()->hint.text == bonus && s.hint_queue_size() == 0);
    const double end = 11.61 + 4.81 + 6.7;
    CHECK(s.hint_up(end - 0.01) && !s.hint_up(end + 0.01));
    // The last text of a run is still drawn fading, but no longer "up" (the Light_Loop closes, the end screen may come).
    s.update(end + 0.1, false);
    CHECK(s.shown_hint() != nullptr && !s.hint_up(end + 0.1) && s.hint_alpha(end + 0.1) > 0);
    s.update(end + game::kHintFadeSeconds + 0.01, false);
    CHECK(s.shown_hint() == nullptr);
}

// every reward kind on_reward handles (plus the Lua / host calls) into one presenter, in an order that leaves
// every lasting switch set.
void feed_everything(game::StoryPresenter& s) {
    const double t = 10.0;
    s.config().flash_duration = 0.25;  // times that survive the save's rebase exactly (the config is not saved)
    s.on_reward("SCREEN_TEXT", P{"TEXT_A", "30", "", "", "", "", "Hint"}, t, 0);
    s.on_reward("SCREEN_TEXT", P{"TEXT_B", "-1", "X_WING", "", "0", "1,2,3", "System"}, t + 0.5, 0);
    s.on_reward("MULTIMEDIA", P{"TEXT_C", "20", "", "", "", "", "Task"}, t + 1.0, 0);
    s.on_reward("FLASH_GUI", P{"b_build", "flash_1"}, t, 0);
    s.on_reward("FLASH_PLANET_GUI", P{"Kuat", "FLASH_TROOPS", "2", "flash_2", "1"}, t, 0);
    s.on_reward("FLASH_FLEET_WITH_UNIT", P{"X_WING", "flash_3"}, t, 0);
    s.on_reward("FLASH_SPECIAL_ABILITY", P{"Stealth", "flash_4"}, t, 0);
    s.on_reward("FLASH_PRODUCTION_CHOICE", P{"Y_WING", "flash_5"}, t, 0);
    s.on_reward("FLASH_GUI", P{"b_gone", "flash_gone"}, t, 0);
    s.on_reward("HIDE_TUTORIAL_CURSOR", P{"flash_gone"}, t, 0);
    s.on_reward("FLASH_ADVANCED_MAP_OBJECT", P{"Moff_Base"}, t, 0);
    s.on_reward("FLASH_PLANET", P{"Ryloth"}, t, 0);
    s.on_reward("FLASH_OBJECT", P{"AT_AT"}, t, 0);
    s.on_reward("FORCE_CLICK_GUI", P{"b_ok"}, t, 0);
    s.on_reward("HIDE_CURSOR_ON_CLICK", P{"1"}, t, 0);
    s.on_reward("HIGHLIGHT_OBJECT", P{"Rebel_Base", "1", "7"}, t, 0);
    s.on_reward("TUTORIAL_DIALOG", P{"TEXT_TUTORIAL", "1"}, t, 0);
    s.on_reward("LOCK_CONTROLS", P{"1"}, t, 0);
    s.on_reward("SCROLL_LOCK", P{"1"}, t, 0);
    s.on_reward("LOCK_PLANET_SELECTION", P{"1"}, t, 0);
    s.on_reward("ENABLE_OBJECTIVE_DISPLAY", P{"0"}, t, 0);
    s.on_reward("SHOW_COMMAND_BAR", P{"0"}, t, 2);
    s.on_reward("SHOW_COMMAND_BAR", P{"0"}, t, 2);
    s.on_reward("STOP_CINEMATIC_MODE", P{}, t, 0);
    s.on_reward("START_CINEMATIC_MODE", P{}, t, 0);
    s.on_reward("DISABLE_MOVIES", P{"1"}, t, 0);
    s.on_reward("DISABLE_RETREAT", P{"Rebel", "1"}, t, 2);
    s.on_reward("HIDE_AUTORESOLVE", P{}, t, 2);
    s.on_reward("USE_RETRY_DIALOG", P{}, t, 2);
    s.on_reward("ACTIVATE_RETRY_DIALOG", P{}, t, 2);
    s.on_reward("ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", P{"Kuat", "0"}, t, 0);
    s.on_reward("SHOW_SMUGGLE_SLOT", P{"NalHutta"}, t, 0);
    s.on_reward("SHOW_RAID_SLOT", P{"Tatooine"}, t, 0);
    s.on_reward("HIDE_RAID_SLOT", P{"Tatooine"}, t, 0);
    s.on_reward("SHOW_STEAL_SLOT", P{"Kuat"}, t, 0);
    s.on_reward("HIDE_STEAL_SLOT", P{"Corulag"}, t, 0);
    s.on_reward("HIDE_SMUGGLE_SLOT", P{"Corulag"}, t, 0);
    s.on_reward("SHOW_SPECIAL_SLOT", P{"NalHutta_Prologue", "CORRUPTION_SLOT", ""}, t, 0);
    s.on_reward("SELECT_PLANET", P{"Ryloth"}, t, 0);
    s.on_reward("ZOOM_IN", P{}, t, 0);
    s.on_reward("ZOOM_OUT", P{}, t, 0);
    s.on_reward("POSITION_CAMERA", P{"Bothawui", "0,-80,0"}, t, 0);
    s.on_reward("SCROLL_CAMERA", P{"Kuat", "1,2,3"}, t, 0);
    s.on_reward("PAUSE_GAME", P{}, t, 0);
    s.on_reward("PAUSE_GALACTIC", P{}, t, 0);
    s.on_reward("UNPAUSE_GALACTIC", P{}, t, 0);
    s.on_reward("PAUSE_GALACTIC_GAME", P{"0"}, t, 0);
    s.on_reward("SET_ADVISOR", P{"0"}, t, 1);
    s.flash_component("b_reinforcement", 2, t);
    s.lua_highlight(42, true, true, 3.5f);
    s.begin_mode(2);
    CHECK(s.tick_advisor(2, 95, {"TEXT_HINT_1", "TEXT_HINT_2"}));
    s.game_message("TEXT_GM");
    s.urgent_message(U"urgent", game::StoryColor{1, 2, 3, 255});
    s.queue_message(U"later", game::StoryColor{4, 5, 6, 255});
    s.update(t + 0.25, false);  // the urgent line shows; three wait (the flashes still run)
}

// Every query of `a` at host time `ta` equals `b`'s at `tb` (the take_* ones are drained from both).
void same_presenter(game::StoryPresenter& a, double ta, game::StoryPresenter& b, double tb) {
    const double d = tb - ta;
    CHECK(a.lines().size() == b.lines().size());
    for (size_t i = 0; i < a.lines().size() && i < b.lines().size(); ++i) {
        const game::StoryTextLine &x = a.lines()[i], &y = b.lines()[i];
        CHECK(x.id == y.id && x.text == y.text && x.color == y.color && x.channel == y.channel);
        CHECK(x.start + d == y.start && x.seconds == y.seconds && x.persistent == y.persistent && x.typewriter == y.typewriter);
    }
    CHECK(a.lines(ta).size() == b.lines(tb).size());
    CHECK(a.arrows() == b.arrows());
    CHECK(a.pointers().size() == b.pointers().size());
    for (size_t i = 0; i < a.pointers().size() && i < b.pointers().size(); ++i) {
        game::StoryPointer p = a.pointers()[i];
        if (p.until >= 0.0) p.until += d;
        CHECK(p == b.pointers()[i]);
    }
    auto shifted = [d](auto v) {
        for (auto& f : v) {
            f.start += d;
            f.until += d;
        }
        return v;
    };
    CHECK(shifted(a.flashes()) == b.flashes());
    CHECK(shifted(a.object_flashes()) == b.object_flashes());
    CHECK(shifted(a.map_flashes()) == b.map_flashes());
    CHECK(a.highlights() == b.highlights());
    CHECK(a.component_flashing("b_build", ta) == b.component_flashing("b_build", tb));
    CHECK((a.shown_hint() == nullptr) == (b.shown_hint() == nullptr));
    if (a.shown_hint() && b.shown_hint()) {
        const game::StoryShownHint &x = *a.shown_hint(), &y = *b.shown_hint();
        CHECK(x.hint.text == y.hint.text && x.hint.color == y.hint.color && x.hint.sound == y.hint.sound);
        CHECK(x.start + d == y.start && x.seconds == y.seconds);
    }
    CHECK(a.hint_alpha(ta) == b.hint_alpha(tb) && a.hint_up(ta) == b.hint_up(tb));
    CHECK(a.hint_queue_size() == b.hint_queue_size());
    CHECK(a.controls_locked() == b.controls_locked() && a.scroll_locked() == b.scroll_locked());
    CHECK(a.planet_selection_locked() == b.planet_selection_locked() && a.objectives_shown() == b.objectives_shown());
    CHECK(a.command_bar_hidden() == b.command_bar_hidden() && a.cinematic_mode() == b.cinematic_mode());
    CHECK(a.movies_disabled() == b.movies_disabled());
    CHECK(a.retry_dialog_used() == b.retry_dialog_used() && a.retry_dialog_requested() == b.retry_dialog_requested());
    CHECK(a.hide_cursor_on_click() == b.hide_cursor_on_click() && a.hide_autoresolve() == b.hide_autoresolve());
    for (uint8_t m = 0; m < 3; ++m) CHECK(a.advisor_enabled(m) == b.advisor_enabled(m) && a.next_hint_index(m) == b.next_hint_index(m));
    for (const char* f : {"REBEL", "EMPIRE"}) CHECK(a.retreat_disabled(f) == b.retreat_disabled(f));
    for (const char* p : {"KUAT", "RYLOTH"}) CHECK(a.corruption_hologram(p) == b.corruption_hologram(p));
    CHECK(!b.corruption_hologram("KUAT") && b.corruption_hologram("RYLOTH"));  // #331 the turned-off planet survives the load
    for (const char* p : {"NalHutta", "Tatooine", "Kuat", "Corulag", "NalHutta_Prologue"})
        for (const char* sl : {"SMUGGLE", "RAID", "STEAL", "CORRUPTION"}) CHECK(a.slot_forced(p, sl) == b.slot_forced(p, sl));
    CHECK(a.handled() == b.handled());
    // The periodic hint clock: the next tick a hint is due (one tick before it nothing is queued, at it one is).
    CHECK(a.tick_advisor(2, 9094, {"H"}) == b.tick_advisor(2, 9094, {"H"}));
    CHECK(a.tick_advisor(2, 9095, {"H"}) == b.tick_advisor(2, 9095, {"H"}));
    CHECK(a.take_objective_display() == b.take_objective_display());
    CHECK(a.take_text_hint_sounds() == b.take_text_hint_sounds());
    CHECK(a.take_retry_request() == b.take_retry_request());
    CHECK(a.hint_started() == b.hint_started());
    CHECK(a.take_camera_commands() == b.take_camera_commands());
    CHECK(a.take_dialogs() == b.take_dialogs());
    CHECK(a.take_forced_clicks() == b.take_forced_clicks());
}

void save_test() {
    alamo::test::section("ref4 t01: save / read gives the same presenter");
    game::StoryPresenter a = make();
    feed_everything(a);
    CHECK(a.retreat_disabled("REBEL") && a.slot_forced("Kuat", "STEAL") && a.slot_forced("NalHutta_Prologue", "CORRUPTION"));
    CHECK(a.retry_dialog_used() && a.cinematic_mode() && a.controls_locked() && !a.advisor_enabled(1) && a.shown_hint());
    CHECK(!a.lines().empty() && !a.arrows().empty() && !a.pointers().empty() && !a.highlights().empty());
    CHECK(!a.flashes().empty() && !a.object_flashes().empty() && !a.map_flashes().empty());
    CHECK(a.hint_queue_size() == 3);
    ByteWriter w;
    a.write(w, 20.0);
    game::StoryPresenter b = make();
    {
        ByteReader r(w.bytes());
        CHECK(b.read(r, 520.0) && r.done());
    }
    ByteWriter w2;  // save / load / save: the same bytes
    b.write(w2, 520.0);
    CHECK(w2.bytes() == w.bytes());
    same_presenter(a, 20.0, b, 520.0);

    alamo::test::section("#149: an idle presenter's save / load / save is byte-identical at any clocks; the advisor clock is saved");
    {
        game::StoryPresenter idle = make();
        CHECK(idle.advisor_step(0, 0, 152.25 + 1.0 / 3.0, false) == 4577 && idle.advisor_step(0, 0, 9.0, true) == 4577);  // paused: no time
        CHECK(idle.advisor_step(2, 300, 0.1, false) == 300 && idle.advisor_step(255, 0, 0.1, false) == 0);
        CHECK(idle.advisor_step(0, 0, 0.0, false) == 4577 && idle.advisor_clock().galactic_started);
        idle.on_reward("LOCK_CONTROLS", P{"1"}, 0.0, 0);  // a lasting state, no timed text
        ByteWriter i1;
        idle.write(i1, 1234.567891);
        game::StoryPresenter back = make();
        ByteReader ir(i1.bytes());
        CHECK(back.read(ir, 98765.4321987) && ir.done());
        ByteWriter i2;
        back.write(i2, 98765.4321987 + 17.125);  // later: nothing in the bytes depends on the clock
        CHECK(i2.bytes() == i1.bytes());
        const game::StoryPresenter::AdvisorClock& c = back.advisor_clock();
        CHECK(c.mode == 0 && c.last_tick == 4577 && c.galactic_seconds == 152.25 + 1.0 / 3.0 && c.galactic_started);
        // a bad clock (mode 7) is refused and changes nothing
        std::vector<uint8_t> bad = i1.bytes();
        bad[bad.size() - 14] = 7;
        game::StoryPresenter keep = make();
        ByteReader br(bad);
        CHECK(!keep.read(br, 0.0) && keep.advisor_clock().mode == 255);
        // Only the current version is read (docs/DECISIONS.md "Save versions: only the current one until 1.0"; #959: v1
        // and v2 were read before): the current bytes stamped with an older version are refused, change nothing, and each
        // refusal names the chunk, the saved version and the version this build reads on the "save" log channel.
        std::vector<std::string> warnings;
        const log::Level level = log::min_level();
        log::set_min_level(log::Level::Warn);
        log::set_sink([&warnings](log::Level lv, std::string_view channel, std::string_view message) {
            if (lv == log::Level::Warn && channel == "save") warnings.emplace_back(message);
        });
        for (uint8_t v = 1; v < 3; ++v) {
            std::vector<uint8_t> older = i1.bytes();
            older[0] = v;
            game::StoryPresenter old = make();
            ByteReader vr(older);
            CHECK(!old.read(vr, 5.0) && !old.controls_locked() && old.advisor_clock().mode == 255);
        }
        log::set_sink(nullptr);
        log::set_min_level(level);
        CHECK(warnings.size() == 2);
        CHECK(!warnings.empty() && warnings.back().find("StoryPresenter") != std::string::npos &&
              warnings.back().find("save version 2") != std::string::npos &&
              warnings.back().find("reads only version 3") != std::string::npos);
    }

    alamo::test::section("ref4 t01: a bad blob is refused and changes nothing");
    game::StoryPresenter c = make();
    c.on_reward("LOCK_CONTROLS", P{"1"}, 0.0, 0);
    std::vector<uint8_t> cut(w.bytes().begin(), w.bytes().end() - 3);
    ByteReader rc(cut);
    CHECK(!c.read(rc, 0.0) && c.controls_locked() && !c.scroll_locked() && c.handled() == 1);
    std::vector<uint8_t> wrong = w.bytes();
    wrong[0] = 99;  // the version
    ByteReader rw(wrong);
    CHECK(!c.read(rw, 0.0) && c.controls_locked() && c.handled() == 1);

    alamo::test::section("ref4 t01: a story without restored presenter state replays the lasting rewards");
    game::StoryPresenter full = make(), replayed = make();
    // The same feed, recorded: a story session without saved presenter state (story_reward_step) feeds only the lasting
    // ones again.
    struct Fed {
        std::string type;
        P p;
        uint8_t mode;
    };
    for (const auto& [type, p, mode] : std::vector<Fed>{
             {"LOCK_CONTROLS", P{"1"}, 0}, {"SCREEN_TEXT", P{"TEXT_A"}, 0}, {"DISABLE_RETREAT", P{"Rebel", "1"}, 2},
             {"SHOW_STEAL_SLOT", P{"Kuat"}, 0}, {"SHOW_SPECIAL_SLOT", P{"NalHutta", "SABOTAGE_SLOT", "1"}, 0},
             {"USE_RETRY_DIALOG", P{}, 2}, {"HIDE_CURSOR_ON_CLICK", P{"1"}, 0}, {"FLASH_GUI", P{"b_build"}, 0},
             {"POSITION_CAMERA", P{"Kuat"}, 0}, {"SET_ADVISOR", P{"0"}, 1}, {"SHOW_COMMAND_BAR", P{"0"}, 2}}) {
        full.on_reward(type, p, 1.0, mode);
        if (game::StoryPresenter::is_lasting_reward(type)) replayed.on_reward(type, p, 0.0, mode);
    }
    CHECK(replayed.controls_locked() && replayed.retreat_disabled("REBEL") && replayed.slot_forced("Kuat", "STEAL"));
    CHECK(replayed.slot_forced("NalHutta", "SABOTAGE") && replayed.retry_dialog_used() && replayed.hide_cursor_on_click());
    CHECK(!replayed.advisor_enabled(1) && replayed.command_bar_hidden());
    CHECK(replayed.lines().empty() && replayed.flashes().empty() && replayed.take_camera_commands().empty());
    CHECK(!game::StoryPresenter::is_lasting_reward("SCREEN_TEXT") && game::StoryPresenter::is_lasting_reward("disable_retreat"));
}

// every Ui row of the sim's story reward table has a handler in the presenter or the media table; every name either
// registers is a row of the table; DUAL_FLASH pairs the next two flashes, FLASH_UNIT takes an arrow slot, SFX is a media cue.
void handler_test() {
    alamo::test::section("ref5 t02: Ui rows have a registered handler");
    size_t ui = 0;
    for (const sim::StoryRewardRow& row : sim::story_reward_table()) {
        if (row.owner != sim::StoryRewardOwner::Ui) continue;
        ++ui;
        const bool ok = game::StoryPresenter::has_reward_handler(row.name) || game::story_reward_media_handles(row.name);
        if (!ok) std::printf("    Ui row without a handler: %.*s\n", static_cast<int>(row.name.size()), row.name.data());
        CHECK(ok);
    }
    CHECK(ui > 50);
    std::set<std::string_view> seen;
    for (const std::string_view n : game::StoryPresenter::reward_names()) {
        CHECK(sim::find_story_reward(n) != nullptr && seen.insert(n).second);
    }
    seen.clear();
    for (const std::string_view n : game::story_reward_media_names()) {
        const sim::StoryRewardRow* row = sim::find_story_reward(n);
        CHECK(row && row->owner == sim::StoryRewardOwner::Ui && seen.insert(n).second);
    }

    alamo::test::section("ref5 t02: DUAL_FLASH alternates the next two flashes (2.5)");
    game::StoryPresenter s = make();
    CHECK(s.on_reward("DUAL_FLASH", P{"2", "0.5"}, 10.0, 0));
    s.on_reward("FLASH_GUI", P{"b_zoom"}, 10.0, 0);
    CHECK(!s.component_flashing("b_zoom", 10.0) && s.arrows().size() == 1);  // held, the arrow is not
    s.on_reward("FLASH_GUI", P{"b_build"}, 10.0, 0);
    CHECK(s.component_flashing("b_zoom", 10.1) && !s.component_flashing("b_build", 10.1));
    CHECK(!s.component_flashing("b_zoom", 10.6) && s.component_flashing("b_build", 10.6));
    CHECK(s.component_flashing("b_zoom", 11.1) && !s.component_flashing("b_zoom", 12.1) && !s.component_flashing("b_build", 12.1));
    {  // a zero time holds nothing: the flash runs as without DUAL_FLASH
        game::StoryPresenter z = make();
        z.on_reward("DUAL_FLASH", P{}, 0.0, 0);
        z.on_reward("FLASH_GUI", P{"b_zoom"}, 0.0, 0);
        CHECK(z.component_flashing("b_zoom", 0.1));
        ByteWriter zw;  // it saves and loads with the flash running
        z.write(zw, 0.0);
        game::StoryPresenter zr = make();
        ByteReader zrr(zw.bytes());
        CHECK(zr.read(zrr, 0.0) && zrr.done() && zr.component_flashing("b_zoom", 0.1));
    }
    s.on_reward("FLASH_GUI", P{"b_next"}, 20.0, 0);  // the pair disarmed it: a flash at once
    CHECK(s.component_flashing("b_next", 20.0));
    s.on_reward("DUAL_FLASH", P{"2", "0.5"}, 30.0, 0);
    s.on_reward("FLASH_GUI", P{"b_a"}, 30.0, 0);
    s.on_reward("HIDE_TUTORIAL_CURSOR", P{"none"}, 30.0, 0);  // clears the held flash and disarms
    s.on_reward("FLASH_GUI", P{"b_b"}, 30.0, 0);
    CHECK(!s.component_flashing("b_a", 30.1) && s.component_flashing("b_b", 30.1));
    s.on_reward("DUAL_FLASH", P{"1", "0.25"}, 40.0, 0);  // a saved held flash stays held
    s.on_reward("FLASH_PLANET_GUI", P{"Kuat", "FLASH_TROOPS"}, 40.0, 0);
    ByteWriter w;
    s.write(w, 40.0);
    game::StoryPresenter r = make();
    ByteReader rd(w.bytes());
    CHECK(r.read(rd, 40.0) && rd.done());
    r.on_reward("FLASH_PLANET_GUI", P{"Ilum", "FLASH_TROOPS"}, 40.0, 0);
    size_t kuat = 0, ilum = 0;
    for (const game::StoryObjectFlash& f : r.object_flashes()) (f.type_name == "Kuat" ? kuat : ilum) += f.start >= 40.0 ? 1u : 0u;
    CHECK(kuat == 2 && ilum == 2);  // 1 s at 0.25 s: four steps, two each

    alamo::test::section("ref5 t02: FLASH_UNIT arrow slot (2.4), SFX cue (§1.22)");
    game::StoryPresenter u = make();
    CHECK(u.on_reward("FLASH_UNIT", P{"production", "Rebel_Infantry_Squad"}, 0.0, 2));
    CHECK(u.arrows().size() == 1 && u.arrows()[0].kind == game::StoryArrow::Kind::Unit && u.arrows()[0].region == "PRODUCTION");
    u.on_reward("FLASH_UNIT", P{"NO_REGION", "Rebel_Infantry_Squad"}, 0.0, 2);  // unknown region: nothing
    CHECK(u.arrows().size() == 1 && u.on_reward("FLASH_TERRAIN", P{"3"}, 0.0, 2));
    std::vector<game::StoryMediaCue> cues;
    game::story_reward_media("SFX", P{"Unit_Select_SFX"}, cues);
    CHECK(cues.size() == 1 && cues[0].kind == game::StoryMediaCue::Kind::Sfx && cues[0].name == "Unit_Select_SFX");
}

// #1053 (0x31d750 per frame, 0x2dff30 at add [H]): the text column hangs from the screen's top-left corner (HUD +0x10dc /
// +0x10e0), 5 right and 10 down; the plate is the back width + 5 wide, or the whole canvas while the cinematic camera runs.
void text_layout_test() {
    const auto near = [](float a, float b) { return a > b - 0.001f && a < b + 0.001f; };
    // 4:3 at 1024 x 768: the corner is (-512, 384), one canvas unit a pixel.
    game::StoryTextLayout l = game::story_text_layout(-512.0f, 384.0f, 1024.0f, 1.0f, 1.0f, 2, false);
    CHECK(near(l.left, -507.0f) && near(l.first_y, 374.0f) && near(l.line_step, 11.0f));
    CHECK(near(l.plate_w, 517.0f) && near(l.plate_h, 26.0f));          // 2 lines of 11 + 4 pixels
    CHECK(near(l.plate_cx, -512.0f + 258.5f + 3.0f));                    // corner + W/2, then 3 pixels right
    CHECK(near(l.plate_cy, 374.0f + 5.5f - 11.0f));                      // midway between line 0's top and line 1's bottom
    CHECK(near(l.wrap_width, 503.0f));                                   // (int)512 - 9
    // Hor+ 16:9 (canvas 1365.33 wide) at 2x pixels: the pixel terms halve; the cinematic camera widens plate and wrap.
    const float w = 1024.0f * 16.0f / 12.0f;
    l = game::story_text_layout(-0.5f * w, 384.0f, w, 0.5f, 0.5f, 3, true);
    CHECK(near(l.left, -0.5f * w + 5.0f) && near(l.first_y, 374.0f));
    CHECK(near(l.plate_w, w) && near(l.plate_h, 33.0f + 2.0f) && near(l.plate_cx, 1.5f));
    CHECK(near(l.plate_cy, 374.0f + 5.5f - 16.5f) && near(l.wrap_width, w - 9.0f));
    // No line: no plate.
    l = game::story_text_layout(-512.0f, 384.0f, 1024.0f, 1.0f, 1.0f, 0, false);
    CHECK(l.plate_h == 0.0f);
}

// #1105: the Kessel intro (STORY_UNDERWORLD_M01_LAND.XML Prolog_Intro_Dialog_New_00): a MULTIMEDIA speech with its text on
// the ALIEN_SPEECH channel, shown until its STORY_SPEECH_DONE removes it, during the Lua cinematic camera with the
// letterbox up. The line is there (subtitles option or not), laid out across the canvas, and drawn over the bars.
void cinematic_text_test() {
    alamo::test::section("speech text during a letterboxed cinematic (#1105)");
    game::StoryPresenter s = make();
    s.config().subtitles = false;
    CHECK(s.on_reward("MULTIMEDIA", P{"TEXT_SPEECH_UW_ACT01_M01_47", "-1", "", "", "", "", "ALIEN_SPEECH", "UW_ACT01_M01_47", "",
                                      "1"},
                      0.0, 0));
    CHECK(s.lines(5.0).size() == 1 && s.lines(5.0)[0].channel == game::StoryTextChannel::AlienSpeech &&
          s.lines(5.0)[0].persistent);
    const float w = 1024.0f * 16.0f / 9.0f;  // 16:9, the cinematic camera on
    const game::StoryTextLayout l = game::story_text_layout(-0.5f * w, 384.0f, w, 1.0f, 1.0f, 1, true);
    CHECK(l.plate_w == w && l.wrap_width == w - 9.0f);
    CHECK(game::story_text_over_letterbox(1.0f, false) && game::story_text_over_letterbox(0.25f, false));
    CHECK(!game::story_text_over_letterbox(0.0f, false) && !game::story_text_over_letterbox(1.0f, true));
    s.on_reward("SCREEN_TEXT", P{"TEXT_SPEECH_UW_ACT01_M01_47", "", "", "Remove"}, 6.0, 0);  // its _Speech_Done
    CHECK(s.lines(6.0).empty());
}

// #1044 (0x455db0 -> 0x456970 [H], docs/re/STORY_REWARDS_ANY_PLAYER.md): the reward dispatch has no local-player test, so
// the rewards of every loaded plot set reach the local HUD: the local player's, an AI faction's, another human's.
void any_plot_test() {
    CHECK(game::story_plot_presented(0));   // the local player's plot set
    CHECK(game::story_plot_presented(3));   // an AI faction's (Story_Plots_Empire_AI_Heroes_EXP in a Zann conquest)
    CHECK(!game::story_plot_presented(-1));  // no player: no plot set was loaded for it
}

// #1385: a new game presents what its story fired before the host first looked (Tutorial_One's welcome hint, cinematic
// mode and camera moves fire on the first story service); a loaded save starts after them.
void playback_test() {
    using Playback = game::StoryPlayback;
    using Screen = Playback::Screen;
    Playback p;
    int session = 0;
    CHECK(!p.mode(Screen::Galactic, 0, &session).clear_text);
    CHECK(p.mode(Screen::BattleLoad, 1, &session).clear_text);
    CHECK(!p.mode(Screen::Battle, 1, &session).clear_text);
    const auto back = p.mode(Screen::Galactic, 1, &session);
    CHECK(back.clear_text && back.unlock);
    CHECK(p.next_event(3) && !p.next_event(3) && p.next_effect(3));
    CHECK(p.first_gui_call(3) == 0 && p.first_gui_call(4) == 3 && p.first_gui_call(1) == 0);
    p.reset_session();
    CHECK(!p.mode(Screen::Battle, 1, &session).clear_text);  // restored text survives address reuse
    CHECK(p.next_event(0) && p.next_effect(0));
#ifdef ALAMO_SIM_HAVE_STORY
    lua::StoryFired late, early, speech;
    late.reward_type = early.reward_type = "DISABLE_RETREAT";
    late.frame = 42;
    early.frame = 11;
    speech.reward_type = "SPEECH";
    std::vector<lua::StoryFired> a{late, speech}, b{early};
    Playback::Plot plots[] = {{a}, {b}};
    lua::StoryModel model;
    auto r = p.consume(plots, {a}, &model, 1, Playback::start(true, false, false));
    CHECK(r.lasting.size() == 2 && r.lasting[0] == &b[0] && r.lasting[1] == &a[0]);
    CHECK(r.galactic.empty() && r.tactical.size() == 2);
    r = p.consume(plots, {a}, &model, 1, Playback::Start::Fresh);
    CHECK(r.lasting.empty() && r.galactic.empty() && r.tactical.empty());
    p.reset_session();
    auto original = make();
    feed_everything(original);
    ByteWriter bytes;
    original.write(bytes, 20.0);
    ByteReader reader(bytes.bytes());
    auto restored = make();
    const auto start = Playback::start(true, restored.read(reader, 520.0), false);
    CHECK(start == Playback::Start::Restored && reader.done());
    CHECK(restored.retreat_disabled("REBEL") && !restored.lines().empty());
    r = p.consume(plots, {a}, &model, 1, start);
    CHECK(r.lasting.empty() && r.galactic.empty() && r.tactical.empty());
    b.push_back(speech);
    plots[1] = {b};
    r = p.consume(plots, {a}, &model, 1, Playback::Start::Fresh);
    CHECK(r.galactic.size() == 1 && r.galactic[0] == &b.back() && r.tactical.empty());
    r = p.consume(plots, {a}, &model, 2, Playback::Start::Fresh);
    CHECK(r.stop_advisor && r.tactical.size() == 2);
    CHECK(p.consume(plots, {}, nullptr, 2, Playback::Start::Fresh).stop_advisor);
    p.reset_session();
    CHECK(p.consume(plots, {}, nullptr, 0, Playback::Start::Fresh).galactic.size() == 4);
    p.reset_session();  // #2286: [AutoSave] was written before its battle's first rewards were presented
    r = p.consume(plots, {a}, &model, 1, Playback::start(true, true, true));
    CHECK(r.lasting.empty() && r.galactic.empty() && r.tactical.size() == 2);
#endif
}

void first_reward_test() {
    CHECK(game::story_first_reward(false, 0) == 0);
    CHECK(game::story_first_reward(false, 34) == 0);   // new game: all 34 opening rewards are presented
    CHECK(game::story_first_reward(true, 34) == 34);   // loaded save: presented before it was saved
    CHECK(game::story_first_reward(true, 0) == 0);
}

// #1528: campaign-start Mission Holocron auto-open does not expire while setup holds LOCK_CONTROLS or a story dialog.
void holocron_auto_open_test() {
    alamo::test::section("holocron auto-open (#1528)");
    // TR Progressive GC: LOCK_CONTROLS from frame 2..357, welcome chapter arrives at frame 338, unlocks at 358.
    game::HolocronAutoOpen a;
    a.arm();
    for (uint64_t f = 0; f <= 337; ++f) CHECK(!a.step(f, false, true));
    CHECK(a.armed && a.unlocked_frames == 0);
    for (uint64_t f = 338; f <= 357; ++f) CHECK(!a.step(f, true, true));
    CHECK(a.armed);
    CHECK(a.step(358, true, false));
    CHECK(!a.armed);
    CHECK(!a.step(359, true, false));

    // Chapter arriving shortly after controls unlock (within 300 unlocked frames) still auto-opens.
    game::HolocronAutoOpen b;
    b.arm();
    for (uint64_t f = 0; f <= 400; ++f) CHECK(!b.step(f, false, true));
    for (uint64_t f = 401; f <= 550; ++f) CHECK(!b.step(f, false, false));
    CHECK(b.armed && b.unlocked_frames == 150);
    CHECK(b.step(551, true, false));
    CHECK(!b.armed);

    // Campaign with no opening chapter expires after 300 unlocked sim frames and never opens.
    game::HolocronAutoOpen c;
    c.arm();
    for (uint64_t f = 0; f <= 350; ++f) CHECK(!c.step(f, false, true));
    for (uint64_t f = 351; f <= 649; ++f) {
        CHECK(!c.step(f, false, false));
        CHECK(c.armed);
    }
    CHECK(!c.step(650, false, false));
    CHECK(!c.armed);
    CHECK(!c.step(651, true, false));

    // Disarming (e.g. a Story_Dialog_Popup=True chapter opened the summary directly) prevents double-open.
    game::HolocronAutoOpen d;
    d.arm();
    d.disarm();
    CHECK(!d.step(10, true, false));
}

}  // namespace

static void advisor_portrait() {
    alamo::game::AdvisorPlayback advisor;
    advisor.light_loop = true;
    advisor.begin_story(-1);
    CHECK(advisor.story_playing() && !advisor.light_loop && !advisor.in_portrait());
    CHECK(advisor.image_page(13) == 13);
    advisor.begin_story(42);
    CHECK(advisor.in_portrait() && advisor.image_page(13) == 42);
    advisor.end_story();
    CHECK(!advisor.story_playing() && advisor.image_page(13) == 13);
}


// #1913 (05b): Ordered victory banner and tactical intro movie/speech playback across skipped and repeated frames.
static void ordered_notice_victory_intro_05b() {
    auto build_sequence = []() {
        std::vector<alamo::game::BattleNoticeTickBatch> seq;
        {
            alamo::game::BattleNoticeTickBatch b;
            b.tick = 1;
            alamo::game::BattleNotice intro;
            intro.tick = 1;
            intro.kind = alamo::game::BattleNoticeKind::IntroCue;
            intro.player = 0;
            intro.speech_event = "Speech_Empire_Intro_Space";
            intro.advisor_movie = "Advisor_Empire_Intro.bik";
            b.notices.push_back(std::move(intro));
            seq.push_back(std::move(b));
        }
        {
            alamo::game::BattleNoticeTickBatch b;
            b.tick = 2;
            alamo::game::BattleNotice rg;
            rg.tick = 2;
            rg.kind = alamo::game::BattleNoticeKind::ReserveGrew;
            rg.player = 0;
            b.notices.push_back(std::move(rg));
            seq.push_back(std::move(b));
        }
        {
            alamo::game::BattleNoticeTickBatch b;
            b.tick = 3;
            alamo::game::BattleNotice vic;
            vic.tick = 3;
            vic.kind = alamo::game::BattleNoticeKind::Victory;
            vic.player = 0;
            vic.won = true;
            vic.corruption_mission = false;
            b.notices.push_back(std::move(vic));
            seq.push_back(std::move(b));
        }
        return seq;
    };

    const auto seq = build_sequence();
    auto run_main_sink = [](const std::vector<alamo::game::BattleNotice>& notices,
                            std::vector<std::string>& log, alamo::game::AdvisorPlayback& advisor) {
        for (const auto& n : notices) {
            if (n.kind == alamo::game::BattleNoticeKind::IntroCue) {
                if (!advisor.story_playing() && !n.advisor_movie.empty()) advisor.light_loop = true;
                log.push_back("tick=" + std::to_string(n.tick) + ":intro:" + n.speech_event + ":" + n.advisor_movie);
            } else if (n.kind == alamo::game::BattleNoticeKind::ReserveGrew) {
                log.push_back("tick=" + std::to_string(n.tick) + ":reserve_flash");
            } else if (n.kind == alamo::game::BattleNoticeKind::Victory) {
                log.push_back("tick=" + std::to_string(n.tick) + ":victory:" + (n.won ? "win" : "lose"));
            }
        }
    };

    // Inline reference
    std::vector<std::string> inline_log;
    {
        alamo::game::OrderedBattleNoticeStream s(16);
        alamo::game::BattleNoticeCursor cur;
        alamo::game::AdvisorPlayback advisor;
        for (const auto& b : seq) {
            uint64_t c = 0;
            CHECK(s.publish(b, &c) == alamo::game::NoticePublishStatus::Ok);
            std::vector<alamo::game::BattleNotice> got;
            cur.consume(s, c, [&](const alamo::game::BattleNotice& n) { got.push_back(n); });
            run_main_sink(got, inline_log, advisor);
        }
        CHECK(advisor.light_loop);
    }

    // Skipped frames (all 3 ticks before 1 draw) + repeated draw at tick 3
    std::vector<std::string> async_log;
    {
        alamo::game::OrderedBattleNoticeStream s(16);
        alamo::game::BattleNoticeCursor cur;
        alamo::game::AdvisorPlayback advisor;
        uint64_t c3 = 0;
        for (const auto& b : seq) CHECK(s.publish(b, &c3) == alamo::game::NoticePublishStatus::Ok);
        std::vector<alamo::game::BattleNotice> got;
        cur.consume(s, c3, [&](const alamo::game::BattleNotice& n) { got.push_back(n); });
        run_main_sink(got, async_log, advisor);
        // Repeated frame: zero notices delivered!
        got.clear();
        CHECK(cur.consume(s, c3, [&](const alamo::game::BattleNotice& n) { got.push_back(n); }) == 0);
        run_main_sink(got, async_log, advisor);
        CHECK(advisor.light_loop);
    }
    CHECK(inline_log.size() == 3);
    CHECK(async_log == inline_log);
}

// #1926 (Simulation 13a): Complete 3-class callback inventory covering every Ui story reward, Lua presentation op,
// story UI notification, and Story_Handle_Esc.
static void story_callback_inventory_1926() {
    alamo::test::section("#1926 (13a): 3-class story and media callback inventory completeness");
    using C = game::StoryCallbackClass;
    using S = game::StoryCallbackSource;

    const auto inv = game::story_callback_inventory();
    CHECK(!inv.empty());

    bool saw_present = false, saw_notify = false, saw_gating = false;
    std::set<std::pair<uint8_t, std::string_view>> unique_entries;
    for (const game::StoryCallbackInventoryEntry& e : inv) {
        CHECK(!e.name.empty() && !e.note.empty());
        CHECK(std::string_view(game::story_callback_class_name(e.callback_class)) != "?");
        CHECK(unique_entries.insert({static_cast<uint8_t>(e.source), e.name}).second);
        if (e.callback_class == C::PresentationOnly) saw_present = true;
        if (e.callback_class == C::GameplayNotification) saw_notify = true;
        if (e.callback_class == C::TickGating) saw_gating = true;
    }
    CHECK(saw_present && saw_notify && saw_gating);

    // Every StoryRewardOwner::Ui row in sim::story_reward_table() must appear in the inventory and agree with classify.
    size_t ui_rewards = 0;
    for (const sim::StoryRewardRow& row : sim::story_reward_table()) {
        if (row.owner != sim::StoryRewardOwner::Ui) continue;
        ++ui_rewards;
        bool found = false;
        for (const game::StoryCallbackInventoryEntry& e : inv) {
            if (e.source == S::StoryReward && e.name == row.name) {
                found = true;
                CHECK(e.callback_class == game::classify_story_reward(row.name, false));
                break;
            }
        }
        CHECK(found);
    }
    CHECK(ui_rewards > 50);

    // Representative PresentationOnly rewards (case-insensitive).
    for (const std::string_view name : {"SCREEN_TEXT", "screen_text", "HIGHLIGHT_OBJECT", "DISABLE_MOVIES",
                                        "ENABLE_OBJECTIVE_DISPLAY", "COMMANDBAR_MOVIE", "SCROLL_CAMERA",
                                        "ACTIVATE_RETRY_DIALOG", "TUTORIAL_DIALOG", "SHOW_COMMAND_BAR"}) {
        CHECK(game::classify_story_reward(name, false) == C::PresentationOnly);
    }
    // Conditional TickGating rewards: Pause_Game_While_Playing movies and blocking speech completion waits.
    for (const std::string_view name : {"START_MOVIE", "MULTIMEDIA", "SPEECH"}) {
        CHECK(game::classify_story_reward(name, false) == C::PresentationOnly);
        CHECK(game::classify_story_reward(name, true) == C::TickGating);
    }
    // Unconditional TickGating pause rewards.
    for (const std::string_view name : {"PAUSE_GAME", "PAUSE_GALACTIC", "PAUSE_GALACTIC_GAME", "UNPAUSE_GALACTIC"}) {
        CHECK(game::classify_story_reward(name, false) == C::TickGating);
    }

#ifdef ALAMO_SIM_HAVE_STORY
    // Every lua::PresentationOp must appear in the inventory and match classify_lua_presentation_op.
    for (size_t i = 0; i < static_cast<size_t>(lua::PresentationOp::Count); ++i) {
        const auto op = static_cast<lua::PresentationOp>(i);
        const std::string_view name = lua::op_name(op);
        bool found = false;
        for (const game::StoryCallbackInventoryEntry& e : inv) {
            if (e.source == S::LuaPresentationOp && e.name == name) {
                found = true;
                CHECK(e.callback_class == game::classify_lua_presentation_op(op, false));
                break;
            }
        }
        CHECK(found);
    }
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::GameMessage) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::RemoveAllText) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::ObjectHighlight) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::ObjectHighlightSmall) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::FadeOn) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::FadeOff) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::LetterBoxOn) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::LetterBoxOff) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::LockControls) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::StartCinematicCamera) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::EndCinematicCamera) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::StartCinematicMode) == C::TickGating);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::EndCinematicMode) == C::TickGating);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::PlayBinkMovie, false) == C::PresentationOnly);
    CHECK(game::classify_lua_presentation_op(lua::PresentationOp::PlayBinkMovie, true) == C::TickGating);
#endif

    // Every StoryUiEvent notification + Story_Handle_Esc must classify as GameplayNotification and appear in inventory.
    for (size_t i = 0; i < static_cast<size_t>(sim::StoryUiEvent::Count); ++i) {
        const auto kind = static_cast<sim::StoryUiEvent>(i);
        const std::string_view type = sim::story_ui_event_type(kind);
        CHECK(game::classify_story_ui_kind(kind) == C::GameplayNotification);
        bool found = false;
        for (const game::StoryCallbackInventoryEntry& e : inv) {
            if (e.source == S::StoryUiNotification && e.name == type) {
                found = true;
                CHECK(e.callback_class == C::GameplayNotification);
                break;
            }
        }
        CHECK(found);
    }
    CHECK(game::classify_story_ui_kind(sim::StoryUiEvent::Count) == C::PresentationOnly);
    CHECK(game::classify_story_esc() == C::GameplayNotification);
    bool esc_found = false;
    for (const game::StoryCallbackInventoryEntry& e : inv) {
        if (e.source == S::StoryEsc && e.name == "Story_Handle_Esc") {
            esc_found = true;
            CHECK(e.callback_class == C::GameplayNotification);
        }
    }
    CHECK(esc_found);
}

// #1926 (Simulation 13a): Owner-side presentation copy resolves text via pinned immutable StoryTextLookup (09e)
// into owned data with zero borrowed pointers; destroying the source text table and StoryFired/PresentationEvent
// containers leaves the copied batch intact, including non-ASCII UTF-8/UTF-32 and missing-ID fallback.
static void story_presentation_batch_copy_1926() {
#ifdef ALAMO_SIM_HAVE_STORY
    alamo::test::section("#1926 (13a): owned presentation batch copy with pinned StoryTextLookup");
    auto live_ui_text = std::make_unique<std::map<std::string, std::string>>();
    (*live_ui_text)["TEXT_INTRO_DE"] = "Angriff \xC3\xBC""ber Kuat \xE2\x80\x94 \xE5\xB8\x9D\xE5\x9B\xBD";
    (*live_ui_text)["TEXT_HINT_FR"] = "Flotte d'\xC3\x89""lite";
    (*live_ui_text)["TEXT_TUT_OK"] = "Press Continue";

    // Pin an immutable snapshot (09e) and destroy the live UI fixture before capturing & consuming.
    auto pinned_table = std::make_shared<const std::map<std::string, std::string>>(*live_ui_text);
    const game::StoryTextLookup pinned_lookup = [pinned_table](std::string_view id, std::string& out) {
        if (const auto it = pinned_table->find(std::string(id)); it != pinned_table->end()) {
            out = it->second;
            return true;
        }
        return false;
    };
    live_ui_text.reset();

    uint64_t batch_seq = 0;
    game::StoryPresentationBatch copied_batch;
    game::StoryPresentationBatch second_batch;
    {
        // Local source vectors destroyed right after capture to verify zero borrowed pointers.
        std::vector<lua::StoryFired> galactic_src;
        {
            lua::StoryFired f;
            f.sequence = 1;
            f.frame = 12;
            f.plot_name = "Story_Test.xml";
            f.event_name = "Ev_ScreenText";
            f.event_type = "STORY_ELAPSED";
            f.reward_type = "SCREEN_TEXT";
            f.reward_params = {lua::StoryParam::of_text("TEXT_INTRO_DE"), lua::StoryParam::of_text("10")};
            galactic_src.push_back(std::move(f));
        }
        {
            lua::StoryFired f;
            f.sequence = 2;
            f.frame = 12;
            f.plot_name = "Story_Test.xml";
            f.event_name = "Ev_Multimedia";
            f.event_type = "STORY_TRIGGER";
            f.reward_type = "MULTIMEDIA";
            f.reward_params = {
                lua::StoryParam::of_text("TEXT_MISSING_1926"),
                lua::StoryParam::of_text("5"),
                lua::StoryParam::of_text(""),
                lua::StoryParam::of_text(""),
                lua::StoryParam::of_text(""),
                lua::StoryParam::of_text(""),
                lua::StoryParam::of_text(""),
                lua::StoryParam::of_text("Speech_Intro_01"),
                lua::StoryParam::of_text("Advisor_Loop"),
                lua::StoryParam::of_text("1"),
            };
            galactic_src.push_back(std::move(f));
        }
        {
            lua::StoryFired f;
            f.sequence = 3;
            f.frame = 12;
            f.plot_name = "Story_Test.xml";
            f.event_name = "Ev_MoviePause";
            f.event_type = "STORY_TRIGGER";
            f.reward_type = "START_MOVIE";
            f.reward_params = {lua::StoryParam::of_text("Empire_Pause_Intro")};
            galactic_src.push_back(std::move(f));
        }
        std::vector<lua::StoryFired> tactical_src;
        {
            lua::StoryFired f;
            f.sequence = 4;
            f.frame = 12;
            f.plot_name = "Story_Tact.xml";
            f.event_name = "Ev_Tutorial";
            f.event_type = "STORY_TRIGGER";
            f.reward_type = "TUTORIAL_DIALOG";
            f.reward_params = {lua::StoryParam::of_text("TEXT_TUT_OK"), lua::StoryParam::of_text("1")};
            tactical_src.push_back(std::move(f));
        }
        std::vector<lua::PresentationEvent> lua_src;
        {
            lua::PresentationEvent e;
            e.frame = 12;
            e.seq = 1;
            e.op = lua::PresentationOp::GameMessage;
            lua::PresentationArg arg;
            arg.kind = lua::PresentationArg::Kind::String;
            arg.text = "TEXT_HINT_FR";
            e.args.push_back(std::move(arg));
            lua_src.push_back(std::move(e));
        }
        {
            lua::PresentationEvent e;
            e.frame = 12;
            e.seq = 2;
            e.op = lua::PresentationOp::PlayBinkMovie;
            lua::PresentationArg arg;
            arg.kind = lua::PresentationArg::Kind::String;
            arg.text = "Empire_Pause_Intro";
            e.args.push_back(std::move(arg));
            lua_src.push_back(std::move(e));
        }
        {
            lua::PresentationEvent e;
            e.frame = 12;
            e.seq = 3;
            e.op = lua::PresentationOp::StartCinematicMode;
            lua_src.push_back(std::move(e));
        }

        std::vector<const lua::StoryFired*> gal_ptrs;
        for (const lua::StoryFired& f : galactic_src) gal_ptrs.push_back(&f);

        game::StoryBatchCaptureContext ctx;
        ctx.session_generation = 7;
        ctx.mode_instance = 3;
        ctx.origin_tick = 12;
        ctx.mode = 1;
        ctx.stop_advisor = false;
        ctx.cinematic_rate_lock = true;
        ctx.movie_pauses_game = [](std::string_view m) { return m == "Empire_Pause_Intro"; };

        copied_batch = game::capture_story_presentation_batch(ctx, batch_seq, {}, gal_ptrs, tactical_src, lua_src,
                                                              pinned_lookup);
        ctx.origin_tick = 13;
        second_batch = game::capture_story_presentation_batch(ctx, batch_seq, {}, {}, {}, {}, pinned_lookup);
    }
    // Release pinned table handle too; copied_batch owns every string/UTF-32 buffer.
    pinned_table.reset();

    CHECK(copied_batch.batch_seq == 1 && second_batch.batch_seq == 2);
    CHECK(copied_batch.session_generation == 7 && copied_batch.mode_instance == 3 && copied_batch.origin_tick == 12);
    CHECK(copied_batch.cinematic_rate_lock && !copied_batch.empty() && second_batch.empty());
    CHECK(copied_batch.rewards.size() == 4);

    // Reward 0: SCREEN_TEXT with non-ASCII UTF-8 + decoded UTF-32.
    const game::CopiedStoryReward& r0 = copied_batch.rewards[0];
    CHECK(r0.reward_type == "SCREEN_TEXT" && r0.callback_class == game::StoryCallbackClass::PresentationOnly);
    CHECK(r0.resolved_text.found && r0.resolved_text.id == "TEXT_INTRO_DE");
    CHECK(r0.resolved_text.utf8 == "Angriff \xC3\xBC""ber Kuat \xE2\x80\x94 \xE5\xB8\x9D\xE5\x9B\xBD");
    CHECK(r0.resolved_text.utf32 == U"Angriff \u00FCber Kuat \u2014 \u5E1D\u56FD");

    // Reward 1: MULTIMEDIA with missing text ID fallback + pre-extracted media cues.
    const game::CopiedStoryReward& r1 = copied_batch.rewards[1];
    CHECK(r1.reward_type == "MULTIMEDIA" && r1.callback_class == game::StoryCallbackClass::PresentationOnly);
    CHECK(!r1.resolved_text.found && r1.resolved_text.id == "TEXT_MISSING_1926");
    CHECK(r1.resolved_text.utf8 == "TEXT_MISSING_1926" && r1.resolved_text.utf32 == U"TEXT_MISSING_1926");
    CHECK(r1.media_cues.size() == 2 && r1.media_cues[0].kind == game::StoryMediaCue::Kind::Speech &&
          r1.media_cues[0].name == "Speech_Intro_01" &&
          r1.media_cues[1].kind == game::StoryMediaCue::Kind::AdvisorMovie &&
          r1.media_cues[1].name == "Advisor_Loop" && r1.media_cues[1].loop);

    // Reward 2: START_MOVIE with Pause_Game_While_Playing -> TickGating.
    const game::CopiedStoryReward& r2 = copied_batch.rewards[2];
    CHECK(r2.reward_type == "START_MOVIE" && r2.callback_class == game::StoryCallbackClass::TickGating);
    CHECK(r2.media_cues.size() == 1 && r2.media_cues[0].kind == game::StoryMediaCue::Kind::Movie &&
          r2.media_cues[0].name == "Empire_Pause_Intro");

    // Reward 3: tactical TUTORIAL_DIALOG.
    const game::CopiedStoryReward& r3 = copied_batch.rewards[3];
    CHECK(r3.tactical && r3.mode == 1 && r3.resolved_text.found && r3.resolved_text.utf8 == "Press Continue");

    // Lua events: GameMessage (non-ASCII), pausing PlayBinkMovie (TickGating), StartCinematicMode (TickGating).
    CHECK(copied_batch.lua_events.size() == 3);
    CHECK(copied_batch.lua_events[0].callback_class == game::StoryCallbackClass::PresentationOnly);
    CHECK(copied_batch.lua_events[0].resolved_text.found &&
          copied_batch.lua_events[0].resolved_text.utf32 == U"Flotte d'\u00C9lite");
    CHECK(copied_batch.lua_events[1].callback_class == game::StoryCallbackClass::TickGating);
    CHECK(copied_batch.lua_events[2].callback_class == game::StoryCallbackClass::TickGating);
#endif
}

// #1926 (Simulation 13a): Gameplay feedback routing via StoryFeedbackRouter + CommandAdmissionQueue + GameSession:
// monotonic StoryFeedbackId, origin_tick preservation, byte-for-byte command parity with GameSession::notify_story_ui /
// story_esc_event, delayed delivery, duplicate suppression, stale generation / mode filtering, and replay non-duplication.
static void story_feedback_router_timing_and_session_1926() {
    alamo::test::section("#1926 (13a): StoryFeedbackRouter filtering, dedup, queue refusal and GameSession parity");
    namespace fs = std::filesystem;

    // ---- Part A: Router unit invariants (filtering, dedup, replay suppression, bounded history, retryable refusal) ----
    {
        game::StoryFeedbackRouter router(/*max_dedup_history=*/2);
        game::CommandAdmissionQueue queue(/*inbox_capacity=*/1, /*reply_capacity=*/4);
        router.set_active_context(/*session_generation=*/2, /*mode_instance=*/5, /*replay_active=*/false);
        CHECK(router.active_session_generation() == 2 && router.active_mode_instance() == 5 && !router.replay_active());
        CHECK(std::string_view(game::story_feedback_result_name(game::StoryFeedbackResult::Submitted)) == "submitted");

        // Invalid notification kind rejected cleanly without mutating queue.
        game::StoryFeedbackEnvelope bad;
        bad.session_generation = 2;
        bad.mode_instance = 5;
        bad.notification.kind = sim::StoryUiEvent::Count;
        CHECK(router.submit_notification(bad, queue).result == game::StoryFeedbackResult::Invalid);
        CHECK(queue.inbox_size() == 0);

        // Stale generation and stale mode dropped without touching queue.
        game::StoryFeedbackEnvelope env;
        env.session_generation = 1;
        env.mode_instance = 5;
        env.origin_tick = 10;
        env.op_key = 101;
        env.notification.kind = sim::StoryUiEvent::MovieDone;
        env.notification.name = "Intro_Movie";
        CHECK(router.submit_notification(env, queue).result == game::StoryFeedbackResult::StaleGeneration);
        env.session_generation = 2;
        env.mode_instance = 4;
        CHECK(router.submit_notification(env, queue).result == game::StoryFeedbackResult::StaleMode);
        CHECK(queue.inbox_size() == 0);

        // Valid submit succeeds with monotonic feedback_id == 1.
        env.mode_instance = 5;
        const game::StoryFeedbackReceipt r1 = router.submit_notification(env, queue);
        CHECK(r1.submitted() && r1.feedback_id == 1 && r1.origin_tick == 10 && r1.admission.stage == game::AckStage::Accepted);

        // Duplicate op_key on same channel is suppressed even before queue drains.
        CHECK(router.submit_notification(env, queue).result == game::StoryFeedbackResult::Duplicate);

        // Different channel (SpeechDone) with same op_key is NOT a duplicate, but queue is full (cap 1) -> RefusedQueue.
        game::StoryFeedbackEnvelope speech = env;
        speech.notification.kind = sim::StoryUiEvent::SpeechDone;
        speech.notification.name = "Speech_Intro";
        const game::StoryFeedbackReceipt full_refusal = router.submit_notification(speech, queue);
        CHECK(full_refusal.result == game::StoryFeedbackResult::RefusedQueue);
        CHECK(full_refusal.admission.refusal == game::AdmissionRefusal::InboxFull);

        // After expanding queue capacity, retrying `speech` succeeds (RefusedQueue did NOT poison dedup!).
        queue.set_capacities(8, 16);
        const game::StoryFeedbackReceipt r2 = router.submit_notification(speech, queue);
        CHECK(r2.submitted() && r2.feedback_id == 2 && r2.origin_tick == 10);
        CHECK(router.submit_notification(speech, queue).result == game::StoryFeedbackResult::Duplicate);

        // Story ESC with op_key 101 also succeeds on its own channel and deduplicates repeats.
        const game::StoryFeedbackReceipt esc1 = router.submit_story_esc(2, 5, 11, 101, queue);
        CHECK(esc1.submitted() && esc1.feedback_id == 3 && esc1.origin_tick == 11);
        CHECK(router.submit_story_esc(2, 5, 11, 101, queue).result == game::StoryFeedbackResult::Duplicate);

        // Explicit caller feedback_id dedup + monotonic continuation.
        game::StoryFeedbackEnvelope explicit_env = env;
        explicit_env.feedback_id = 10;
        explicit_env.op_key = 0;
        const game::StoryFeedbackReceipt r10 = router.submit_notification(explicit_env, queue);
        CHECK(r10.submitted() && r10.feedback_id == 10);
        CHECK(router.submit_notification(explicit_env, queue).result == game::StoryFeedbackResult::Duplicate);
        explicit_env.feedback_id = game::kNoStoryFeedbackId;
        const game::StoryFeedbackReceipt r11 = router.submit_notification(explicit_env, queue);
        CHECK(r11.submitted() && r11.feedback_id == 11);

        // Mode change clears per-(gen, mode) dedup history while keeping StoryFeedbackId monotonic.
        router.set_active_context(2, 6, false);
        env.mode_instance = 6;
        const game::StoryFeedbackReceipt r12 = router.submit_notification(env, queue);
        CHECK(r12.submitted() && r12.feedback_id == 12);

        // Replay mode suppresses without enqueueing.
        const size_t inbox_before_replay = queue.inbox_size();
        router.set_replay_active(true);
        CHECK(router.submit_notification(env, queue).result == game::StoryFeedbackResult::SuppressedReplay);
        CHECK(router.submit_story_esc(2, 6, 12, 999, queue).result == game::StoryFeedbackResult::SuppressedReplay);
        CHECK(queue.inbox_size() == inbox_before_replay);

        const game::StoryFeedbackStats st = router.stats();
        CHECK(st.submitted == 6 && st.suppressed_replay == 2 && st.dropped_stale_gen == 1 &&
              st.dropped_stale_mode == 1 && st.dropped_duplicate == 4 && st.refused_queue == 1);
    }

    // ---- Part B: Live GameSession + CommandAdmissionQueue byte-for-byte parity, delayed delivery & replay ----
    const fs::path root = fs::temp_directory_path() / "alamo_story_feedback_1926";
    std::error_code ec;
    remove_all_long(root, ec);
    const fs::path xml = root / "Data/XML";
    const char* kTypes = R"(<GS>
 <Planet Name="GS_Planet"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value></Planet>
 <SpaceUnit Name="GS_Frigate"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Behavior>SELECTABLE</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>800</Space_FOW_Reveal_Range></SpaceUnit>
</GS>
)";
    const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
</Factions>
)";
    alamo::test::write_file(xml / "GameObjectFiles.xml", "<GameObjectFiles><File>GSTypes.xml</File></GameObjectFiles>\n");
    alamo::test::write_file(xml / "GSTypes.xml", alamo::test::with_galactic_dummies(kTypes));
    alamo::test::write_file(xml / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
    alamo::test::write_file(xml / "FactionFiles.xml", "<FactionFiles><File>GSFactions.xml</File></FactionFiles>\n");
    alamo::test::write_file(xml / "GSFactions.xml", kFactions);
    alamo::test::write_file(xml / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    alamo::test::write_file(xml / "CampaignFiles.xml", "<CampaignFiles><File>GSCampaigns.xml</File></CampaignFiles>\n");
    alamo::test::write_file(
        xml / "GSCampaigns.xml",
        "<Campaigns><Campaign Name=\"GC_1926\"><Locations>GS_Planet</Locations>"
        "<Is_Listed>Yes</Is_Listed><Starting_Active_Player>Empire</Starting_Active_Player>"
        "<Starting_Credits>Empire, 1000</Starting_Credits>"
        "<Starting_Tech_Level>Empire, 1</Starting_Tech_Level>"
        "<Story_Name>Empire, Story_Plots_1926.xml</Story_Name>"
        "<Starting_Forces>Empire, GS_Planet, GS_Frigate</Starting_Forces>"
        "</Campaign></Campaigns>\n");
    alamo::test::write_file(
        xml / "Story_Plots_1926.xml",
        "<Story_Mode_Plots><Active_Plot>Story_1926.xml</Active_Plot><Suspended_Plot /></Story_Mode_Plots>\n");
    alamo::test::write_file(
        xml / "Story_1926.xml",
        "<Story>\n"
        " <Event Name=\"OnMovieDone\"><Event_Type>STORY_MOVIE_DONE</Event_Type><Event_Param1>Intro_1926</Event_Param1>"
        "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>MovieDoneFlag</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
        " <Event Name=\"OnSpeechDone\"><Event_Type>STORY_SPEECH_DONE</Event_Type><Event_Param1>Speech_1926</Event_Param1>"
        "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>SpeechDoneFlag</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
        " <Event Name=\"OnContinue\"><Event_Type>STORY_GENERIC</Event_Type><Event_Param1>Continue_Tutorial</Event_Param1>"
        "<Perpetual>True</Perpetual></Event>\n"
        "</Story>\n");
    alamo::test::write_file(
        xml / "GameConstants.xml",
        "<GameConstants><Damage_Types>Damage_Default</Damage_Types>"
        "<Armor_Types>Armor_Default, Armor_Ship</Armor_Types></GameConstants>\n");

    game::GameData data;
    std::string err;
    CHECK(game::load_game_data_dir(path_to_utf8(root), data, &err));
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "GC_1926";
    spec.seed = 1926;

    sim::StoryUiNotification n_movie;
    n_movie.kind = sim::StoryUiEvent::MovieDone;
    n_movie.name = "Intro_1926";

    sim::StoryUiNotification n_speech;
    n_speech.kind = sim::StoryUiEvent::SpeechDone;
    n_speech.name = "Speech_1926";

    sim::StoryUiNotification n_generic;
    n_generic.kind = sim::StoryUiEvent::Generic;
    n_generic.name = "Continue_Tutorial";

    // Run 1: Direct GameSession::notify_story_ui + story_esc_event reference.
    commands::CommandRecording direct_rec;
    std::vector<CrcRecord> direct_crc;
    game::PortEventStats direct_port;
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession s(data, js, spec);
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, &direct_rec));
        CHECK(s.tick());
        CHECK(s.notify_story_ui(n_movie));
        CHECK(s.notify_story_ui(n_speech));
        CHECK(s.notify_story_ui(n_generic));
        CHECK(s.submit(game::story_esc_event()).ok());
        for (int i = 0; i < 6; ++i) CHECK(s.tick());
        direct_crc = s.host().crc_log().records;
        direct_port = s.port_stats();
    }

    // Run 2: Routed through StoryFeedbackRouter + CommandAdmissionQueue::enqueue_gameplay_feedback.
    commands::CommandRecording routed_rec;
    std::vector<CrcRecord> routed_crc;
    game::PortEventStats routed_port;
    uint64_t normal_effect_tick = 0;
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession s(data, js, spec);
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, &routed_rec));
        CHECK(s.tick());

        game::CommandAdmissionQueue queue;
        game::StoryFeedbackRouter router;
        router.set_active_context(1, 1, false);

        const uint64_t origin_tick = s.ticks();
        const auto r_mov = router.submit_notification({0, 1, 1, origin_tick, 501, n_movie}, queue);
        const auto r_mov_dup = router.submit_notification({0, 1, 1, origin_tick, 501, n_movie}, queue);
        const auto r_stale_gen = router.submit_notification({0, 0, 1, origin_tick, 502, n_speech}, queue);
        const auto r_stale_mode = router.submit_notification({0, 1, 9, origin_tick, 503, n_speech}, queue);
        const auto r_sp = router.submit_notification({0, 1, 1, origin_tick, 504, n_speech}, queue);
        const auto r_gen = router.submit_notification({0, 1, 1, origin_tick, 505, n_generic}, queue);
        const auto r_gen_dup = router.submit_notification({0, 1, 1, origin_tick, 505, n_generic}, queue);
        const auto r_esc = router.submit_story_esc(1, 1, origin_tick, 506, queue);
        const auto r_esc_dup = router.submit_story_esc(1, 1, origin_tick, 506, queue);

        CHECK(r_mov.submitted() && r_mov.feedback_id == 1);
        CHECK(r_mov_dup.result == game::StoryFeedbackResult::Duplicate);
        CHECK(r_stale_gen.result == game::StoryFeedbackResult::StaleGeneration);
        CHECK(r_stale_mode.result == game::StoryFeedbackResult::StaleMode);
        CHECK(r_sp.submitted() && r_sp.feedback_id == 2);
        CHECK(r_gen.submitted() && r_gen.feedback_id == 3);
        CHECK(r_gen_dup.result == game::StoryFeedbackResult::Duplicate);
        CHECK(r_esc.submitted() && r_esc.feedback_id == 4);
        CHECK(r_esc_dup.result == game::StoryFeedbackResult::Duplicate);

        const auto drained = queue.drain_on_owner(s, 1, 1);
        CHECK(drained.commands_scheduled == 4 && drained.refused == 0);
        std::vector<game::AdmissionAck> replies;
        queue.take_replies(replies);
        CHECK(replies.size() == 4);
        normal_effect_tick = replies[0].effect_tick;
        for (size_t i = 0; i < replies.size(); ++i) {
            CHECK(replies[i].stage == game::AckStage::Scheduled && replies[i].is_gameplay_feedback);
            const auto rec = router.find_record_by_request(replies[i].id);
            CHECK(rec.has_value() && rec->feedback_id == static_cast<game::StoryFeedbackId>(i + 1) &&
                  rec->origin_tick == origin_tick);
        }

        for (int i = 0; i < 6; ++i) CHECK(s.tick());
        routed_crc = s.host().crc_log().records;
        routed_port = s.port_stats();
#ifdef ALAMO_SIM_HAVE_STORY
        if (const sim::StorySession* story = s.host().story(); story && story->plot_set_count() > 0) {
            CHECK(story->model(0).flag("MovieDoneFlag") == 1);
            CHECK(story->model(0).flag("SpeechDoneFlag") == 1);
        }
#endif
    }

    // Exact byte-for-byte command stream parity and identical CRC log.
    CHECK(routed_rec.to_bytes() == direct_rec.to_bytes());
    CHECK(routed_crc == direct_crc);
    CHECK(routed_port.story_ui == direct_port.story_ui && routed_port.story_esc == direct_port.story_esc);
    CHECK(routed_port.story_ui == 3 && routed_port.story_esc == 1);

    // Run 3: Delayed delivery preserves origin_tick while advancing effect_tick to the actual admission tick,
    // emits identical serialized command payload bytes to immediate delivery, rejects stale-mode callbacks with
    // zero newly admitted recording bytes, and admits valid new-mode callbacks with strictly greater StoryFeedbackId.
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        jobs::JobSystem ref_js(jobs::JobSystemConfig{0});
        game::GameSession s(data, js, spec);
        game::GameSession ref_s(data, ref_js, spec);
        commands::CommandRecording delayed_rec;
        commands::CommandRecording expected_delayed_rec;
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, &delayed_rec));
        CHECK(ref_s.start(&diag, nullptr, &expected_delayed_rec));
        CHECK(s.tick());
        CHECK(ref_s.tick());
        const uint64_t captured_origin_tick = s.ticks();

        // Simulate 3 ticks of presentation delay before callback arrives.
        for (int i = 0; i < 3; ++i) {
            CHECK(s.tick());
            CHECK(ref_s.tick());
        }

        game::CommandAdmissionQueue queue;
        game::StoryFeedbackRouter router;
        router.set_active_context(1, 1, false);
        const auto delayed_r = router.submit_notification({0, 1, 1, captured_origin_tick, 701, n_movie}, queue);
        CHECK(delayed_r.submitted() && delayed_r.feedback_id == 1 && delayed_r.origin_tick == captured_origin_tick);
        const auto drained = queue.drain_on_owner(s, 1, 1);
        CHECK(drained.commands_scheduled == 1);
        std::vector<game::AdmissionAck> replies;
        queue.take_replies(replies);
        CHECK(replies.size() == 1 && replies[0].stage == game::AckStage::Scheduled && replies[0].is_gameplay_feedback);
        const uint64_t delayed_effect_tick = replies[0].effect_tick;
        const commands::SubmitResult ref_movie_sub = ref_s.submit(game::story_ui_event(n_movie));
        CHECK(ref_movie_sub.ok());
        CHECK(delayed_effect_tick == ref_movie_sub.scheduled_tick);
        CHECK(delayed_effect_tick == normal_effect_tick + 3 && delayed_effect_tick > normal_effect_tick);
        const auto rec = router.find_record_by_request(replies[0].id);
        CHECK(rec.has_value() && rec->origin_tick == captured_origin_tick && rec->feedback_id == delayed_r.feedback_id);

        // Drain the delayed batch into the recordings and verify exact payload + stream byte parity.
        CHECK(delayed_effect_tick < s.ticks() + 16);
        while (s.ticks() <= delayed_effect_tick) {
            CHECK(s.tick());
            CHECK(ref_s.tick());
        }
        CHECK(delayed_rec.batches.size() == 1 && delayed_rec.batches[0].tick == delayed_effect_tick &&
              delayed_rec.batches[0].commands.size() == 1);
        CHECK(!direct_rec.batches.empty() && direct_rec.batches[0].commands.size() == 4);
        std::vector<uint8_t> immediate_movie_payload;
        std::vector<uint8_t> delayed_movie_payload;
        commands::encode_payload(direct_rec.batches[0].commands[0].payload, immediate_movie_payload);
        commands::encode_payload(delayed_rec.batches[0].commands[0].payload, delayed_movie_payload);
        CHECK(delayed_movie_payload == immediate_movie_payload);
        const std::vector<uint8_t> bytes_before_mode_switch = delayed_rec.to_bytes();
        CHECK(bytes_before_mode_switch == expected_delayed_rec.to_bytes());
        CHECK(s.port_stats().story_ui == 1);

        // Mode switches to 2 before a delayed callback from mode 1 arrives -> dropped cleanly with 0 admitted bytes.
        router.set_active_context(1, 2, false);
        CHECK(router.active_mode_instance() == 2);
        CHECK(router.submit_notification({0, 1, 1, captured_origin_tick, 702, n_speech}, queue).result ==
              game::StoryFeedbackResult::StaleMode);
        CHECK(queue.inbox_size() == 0);
        CHECK(queue.drain_on_owner(s, 1, 2).commands_scheduled == 0);
        for (int i = 0; i < 2; ++i) {
            CHECK(s.tick());
            CHECK(ref_s.tick());
        }
        const std::vector<uint8_t> bytes_after_stale = delayed_rec.to_bytes();
        CHECK(delayed_rec.batches.size() == 1 && delayed_rec.command_count() == 1);
        CHECK(bytes_after_stale.size() == bytes_before_mode_switch.size());
        CHECK(bytes_after_stale == expected_delayed_rec.to_bytes());
        CHECK(s.port_stats().story_ui == 1);

        // Valid new-mode (mode 2) feedback is admitted with strictly greater StoryFeedbackId, expected effect_tick,
        // and exact expected command stream bytes.
        const uint64_t mode2_origin_tick = s.ticks();
        const auto mode2_r = router.submit_notification({0, 1, 2, mode2_origin_tick, 703, n_generic}, queue);
        CHECK(mode2_r.submitted() && mode2_r.feedback_id > delayed_r.feedback_id &&
              mode2_r.feedback_id == delayed_r.feedback_id + 1 && mode2_r.origin_tick == mode2_origin_tick);
        const auto drained_mode2 = queue.drain_on_owner(s, 1, 2);
        CHECK(drained_mode2.commands_scheduled == 1);
        replies.clear();
        queue.take_replies(replies);
        CHECK(replies.size() == 1 && replies[0].stage == game::AckStage::Scheduled && replies[0].is_gameplay_feedback);
        const uint64_t mode2_effect_tick = replies[0].effect_tick;
        const commands::SubmitResult ref_mode2_sub = ref_s.submit(game::story_ui_event(n_generic));
        CHECK(ref_mode2_sub.ok());
        CHECK(mode2_effect_tick == ref_mode2_sub.scheduled_tick && mode2_effect_tick > delayed_effect_tick);
        const auto rec2 = router.find_record_by_request(replies[0].id);
        CHECK(rec2.has_value() && rec2->feedback_id == mode2_r.feedback_id &&
              rec2->origin_tick == mode2_origin_tick && rec2->mode_instance == 2);

        CHECK(mode2_effect_tick < s.ticks() + 16);
        while (s.ticks() <= mode2_effect_tick) {
            CHECK(s.tick());
            CHECK(ref_s.tick());
        }
        const std::vector<uint8_t> bytes_after_mode2 = delayed_rec.to_bytes();
        CHECK(delayed_rec.batches.size() == 2 && delayed_rec.command_count() == 2);
        CHECK(delayed_rec.batches[1].tick == mode2_effect_tick && delayed_rec.batches[1].commands.size() == 1);
        CHECK(bytes_after_mode2.size() > bytes_after_stale.size());
        CHECK(bytes_after_mode2 == expected_delayed_rec.to_bytes());
        std::vector<uint8_t> immediate_generic_payload;
        std::vector<uint8_t> mode2_generic_payload;
        commands::encode_payload(direct_rec.batches[0].commands[2].payload, immediate_generic_payload);
        commands::encode_payload(delayed_rec.batches[1].commands[0].payload, mode2_generic_payload);
        CHECK(mode2_generic_payload == immediate_generic_payload);
        CHECK(s.port_stats().story_ui == 2);
        CHECK(s.host().crc_log().records == ref_s.host().crc_log().records);
    }

    // Run 4: Replay mode suppresses live callbacks (never enqueues or records twice) and reproduces exact CRC log.
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession s(data, js, spec);
        std::vector<std::string> diag;
        CHECK(s.start(&diag, &routed_rec, nullptr));
        CHECK(s.replay_active());

        game::CommandAdmissionQueue queue;
        game::StoryFeedbackRouter router;
        router.set_active_context(1, 1, /*replay_active=*/true);

        CHECK(s.tick());
        CHECK(router.submit_notification({0, 1, 1, s.ticks(), 801, n_movie}, queue).result ==
              game::StoryFeedbackResult::SuppressedReplay);
        CHECK(router.submit_notification({0, 1, 1, s.ticks(), 802, n_speech}, queue).result ==
              game::StoryFeedbackResult::SuppressedReplay);
        CHECK(router.submit_story_esc(1, 1, s.ticks(), 803, queue).result ==
              game::StoryFeedbackResult::SuppressedReplay);
        CHECK(queue.inbox_size() == 0);
        for (int i = 0; i < 6; ++i) CHECK(s.tick());

        CHECK(s.host().crc_log().records == routed_crc);
        CHECK(s.port_stats().story_ui == 3 && s.port_stats().story_esc == 1);
    }

    remove_all_long(root, ec);
}

// #1927 (Simulation 13b): StoryPresentationBatch classification drives MediaGateFence + SimGatePoller:
// PresentationOnly rewards open zero gates and advance controlled-clock ticks unimpeded every 33 ms;
// TickGating START_MOVIE (movie_pauses_game == true) opens a PausingMovie gate that holds SimHold::Movie across
// multiple periods while controls still service, refuses ack without STORY_MOVIE_DONE, and advances the next tick
// immediately only after supply_feedback_and_ack delivers STORY_MOVIE_DONE.
static void story_presentation_batch_and_media_gate_1927() {
#ifdef ALAMO_SIM_HAVE_STORY
    alamo::test::section("#1927 (13b): StoryPresentationBatch -> MediaGateFence + SimGatePoller");
    constexpr uint64_t kGen = 4;
    constexpr uint64_t kMode = 2;

    game::SimGatePoller poller(33, 33);
    game::MediaGateFence fence;
    game::SimGateInput base;
    base.screen = game::SimGateInput::Screen::Battle;
    base.session = true;

    const game::StoryTextLookup text_lookup = [](std::string_view id, std::string& out) {
        if (id == "TEXT_BRIEF_1927") {
            out = "Fleet ready for jump";
            return true;
        }
        return false;
    };

    uint64_t batch_seq = 0;
    uint64_t sim_tick = 0;
    bool pending_control = false;
    uint32_t controls_applied = 0;
    std::vector<std::string> timeline;
    std::vector<sim::StoryUiNotification> admitted_notifications;

    auto admit = [&](const game::MediaGateFeedback& fb) {
        sim::StoryUiNotification n;
        CHECK(game::read_story_ui_event(fb.event, n));
        admitted_notifications.push_back(n);
        timeline.push_back("feedback:" + n.name);
    };
    auto service = [&]() -> game::SimGatePoller::ControlPollState {
        game::SimGatePoller::ControlPollState cs;
        if (pending_control) {
            pending_control = false;
            ++controls_applied;
            ++cs.serviced;
        }
        return cs;
    };
    auto step_one = [&](uint64_t& after) -> bool {
        ++sim_tick;
        after = sim_tick;
        timeline.push_back("tick:" + std::to_string(sim_tick));
        return true;
    };

    auto open_gating_rewards = [&](const game::StoryPresentationBatch& batch) {
        std::vector<game::MediaGateOpId> opened;
        for (const game::CopiedStoryReward& r : batch.rewards) {
            if (r.callback_class != game::StoryCallbackClass::TickGating) continue;
            if (r.reward_type == "START_MOVIE" && !r.params.empty()) {
                opened.push_back(fence.open_gate(game::MediaGateRequest::pausing_movie(
                    batch.session_generation, batch.mode_instance, batch.origin_tick, r.params[0])));
            }
        }
        return opened;
    };

    game::StoryBatchCaptureContext ctx;
    ctx.session_generation = kGen;
    ctx.mode_instance = kMode;
    ctx.origin_tick = 0;
    ctx.mode = 1;
    ctx.movie_pauses_game = [](std::string_view m) { return m == "Empire_Pause_Intro"; };

    // Phase 1: PresentationOnly batch (SCREEN_TEXT + non-pausing advisor COMMANDBAR_MOVIE).
    {
        std::vector<lua::StoryFired> pres_src;
        {
            lua::StoryFired f;
            f.sequence = 1;
            f.frame = 0;
            f.plot_name = "Story_1927.xml";
            f.event_name = "Ev_BriefText";
            f.event_type = "STORY_ELAPSED";
            f.reward_type = "SCREEN_TEXT";
            f.reward_params = {lua::StoryParam::of_text("TEXT_BRIEF_1927"), lua::StoryParam::of_text("5")};
            pres_src.push_back(std::move(f));
        }
        {
            lua::StoryFired f;
            f.sequence = 2;
            f.frame = 0;
            f.plot_name = "Story_1927.xml";
            f.event_name = "Ev_AdvisorLoop";
            f.event_type = "STORY_TRIGGER";
            f.reward_type = "COMMANDBAR_MOVIE";
            f.reward_params = {lua::StoryParam::of_text("Advisor_NonPausing"), lua::StoryParam::of_text("1")};
            pres_src.push_back(std::move(f));
        }
        std::vector<const lua::StoryFired*> ptrs;
        for (const lua::StoryFired& f : pres_src) ptrs.push_back(&f);

        const game::StoryPresentationBatch pres_batch =
            game::capture_story_presentation_batch(ctx, batch_seq, {}, ptrs, {}, {}, text_lookup);
        CHECK(pres_batch.rewards.size() == 2);
        CHECK(pres_batch.rewards[0].callback_class == game::StoryCallbackClass::PresentationOnly &&
              pres_batch.rewards[0].resolved_text.found &&
              pres_batch.rewards[0].resolved_text.utf8 == "Fleet ready for jump");
        CHECK(pres_batch.rewards[1].callback_class == game::StoryCallbackClass::PresentationOnly &&
              pres_batch.rewards[1].media_cues.size() == 1 &&
              pres_batch.rewards[1].media_cues[0].kind == game::StoryMediaCue::Kind::AdvisorMovie &&
              pres_batch.rewards[1].media_cues[0].name == "Advisor_NonPausing" &&
              pres_batch.rewards[1].media_cues[0].loop);

        const auto opened = open_gating_rewards(pres_batch);
        CHECK(opened.empty());
        CHECK(fence.active_gate_count() == 0 && !fence.has_active_gate(kGen, kMode) &&
              fence.stats().gates_opened == 0);
    }

    // Controlled clock advances unimpeded on every 33 ms period.
    for (uint32_t i = 0; i < 3; ++i) {
        const auto r =
            game::poll_with_media_gate(poller, fence, kGen, kMode, i * 33u, base, admit, service, step_one);
        CHECK(!r.held_by_media_gate && r.poll.hold == game::SimHold::None && r.poll.ticked);
        CHECK(r.poll.tick_after == static_cast<uint64_t>(i + 1) && sim_tick == static_cast<uint64_t>(i + 1));
    }

    // Phase 2: TickGating batch (START_MOVIE with movie_pauses_game == true).
    game::MediaGateOpId movie_op = game::kNoMediaGateOpId;
    {
        ctx.origin_tick = sim_tick;
        lua::StoryFired f;
        f.sequence = 3;
        f.frame = static_cast<uint32_t>(sim_tick);
        f.plot_name = "Story_1927.xml";
        f.event_name = "Ev_PauseMovie";
        f.event_type = "STORY_TRIGGER";
        f.reward_type = "START_MOVIE";
        f.reward_params = {lua::StoryParam::of_text("Empire_Pause_Intro")};
        const lua::StoryFired* ptrs[] = {&f};

        const game::StoryPresentationBatch gating_batch =
            game::capture_story_presentation_batch(ctx, batch_seq, {}, ptrs, {}, {}, text_lookup);
        CHECK(gating_batch.rewards.size() == 1);
        CHECK(gating_batch.rewards[0].reward_type == "START_MOVIE" &&
              gating_batch.rewards[0].callback_class == game::StoryCallbackClass::TickGating);
        CHECK(gating_batch.rewards[0].media_cues.size() == 1 &&
              gating_batch.rewards[0].media_cues[0].kind == game::StoryMediaCue::Kind::Movie &&
              gating_batch.rewards[0].media_cues[0].name == "Empire_Pause_Intro");

        const auto opened = open_gating_rewards(gating_batch);
        CHECK(opened.size() == 1 && opened[0] != game::kNoMediaGateOpId);
        movie_op = opened[0];
        CHECK(fence.has_active_gate(kGen, kMode) && fence.active_gate_count() == 1);
    }

    // Controlled clock holds (SimHold::Movie, ticked == false) across multiple 33 ms periods while controls service.
    for (uint32_t period = 3; period < 6; ++period) {
        if (period == 4) pending_control = true;
        const auto r =
            game::poll_with_media_gate(poller, fence, kGen, kMode, period * 33u, base, admit, service, step_one);
        CHECK(r.held_by_media_gate && r.poll.hold == game::SimHold::Movie && !r.poll.ticked && sim_tick == 3);
        if (period == 4) CHECK(r.poll.controls_serviced == 1 && controls_applied == 1);
    }
    CHECK(controls_applied == 1 && admitted_notifications.empty());

    // Refuses ack without STORY_MOVIE_DONE feedback (MissingRequiredFeedback) and keeps holding.
    CHECK(fence.acknowledge(movie_op, kGen, kMode) == game::MediaGateAckStatus::MissingRequiredFeedback);
    CHECK(fence.has_active_gate(kGen, kMode) && fence.stats().rejected_missing_feedback == 1);
    {
        const auto r = game::poll_with_media_gate(poller, fence, kGen, kMode, 198u, base, admit, service, step_one);
        CHECK(r.held_by_media_gate && r.poll.hold == game::SimHold::Movie && !r.poll.ticked && sim_tick == 3);
    }

    // Advances the next tick immediately ONLY after supply_feedback_and_ack delivers STORY_MOVIE_DONE.
    CHECK(fence.supply_feedback_and_ack(movie_op, kGen, kMode,
                                        game::make_movie_done_feedback("Empire_Pause_Intro")) ==
          game::MediaGateAckStatus::Acknowledged);
    CHECK(!fence.has_active_gate(kGen, kMode) && fence.active_gate_count() == 0);
    {
        const auto r = game::poll_with_media_gate(poller, fence, kGen, kMode, 198u, base, admit, service, step_one);
        CHECK(!r.held_by_media_gate && r.poll.hold == game::SimHold::None && r.reserved_feedback_drained == 1 &&
              r.poll.ticked && r.poll.tick_after == 4 && sim_tick == 4);
    }
    CHECK(admitted_notifications.size() == 1 &&
          admitted_notifications[0].kind == sim::StoryUiEvent::MovieDone &&
          admitted_notifications[0].name == "Empire_Pause_Intro" && !admitted_notifications[0].tactical);
    CHECK(timeline.size() == 5 && timeline[0] == "tick:1" && timeline[1] == "tick:2" && timeline[2] == "tick:3" &&
          timeline[3] == "feedback:Empire_Pause_Intro" && timeline[4] == "tick:4");
    CHECK(fence.stats().gates_opened == 1 && fence.stats().gates_acknowledged == 1 &&
          fence.stats().feedback_reserved_delivered == 1);
#endif
}

int main() {
    advisor_portrait();
    text_test();
    pointer_test();
    colors_test();  // mcx4 t14 / t15
    count_flash_test();  // mcx4 t14
    lock_test();
    advisor_test();
    hint_queue_test();
    save_test();  // ref4 t01
    handler_test();  // ref5 t02
    text_layout_test();  // #1053
    cinematic_text_test();  // #1105
    any_plot_test();        // #1044
    playback_test();
    first_reward_test();    // #1385
    holocron_auto_open_test();  // #1528
    ordered_notice_victory_intro_05b();  // #1913 (05b)
    story_callback_inventory_1926();  // #1926 (13a)
    story_presentation_batch_copy_1926();  // #1926 (13a)
    story_feedback_router_timing_and_session_1926();  // #1926 (13a)
    story_presentation_batch_and_media_gate_1927();  // #1927 (13b)
    campaign_special_1938::run_campaign_special_cases_1938();  // #1938 (19b)
    return alamo::test::report("alamo_game_story_present_tests");
}
