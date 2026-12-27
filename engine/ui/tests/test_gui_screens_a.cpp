// test_gui_screens: tests split from test_gui_screens.cpp.
#include "test_gui_screens_common.hpp"

namespace test_gui_screens_t {

// ---- in-game screens ------------------------------------------------------------------------------------------
void test_screens() {
    Env env;
    GameScreens gs;
    gs.init(env.gui);
    std::vector<ScreenAction> acts;
    std::vector<commands::EventData> cmds;

    // Message box: 2 buttons -> IDD_DIALOG_BOX2, real click on the right button -> result 1.
    MessageBoxSpec m;
    m.tag = "quit?";
    m.caption = U"Leave the battle?";
    m.lines = {U"Unsaved progress will be lost."};
    m.buttons = {U"Yes", U"No"};
    CHECK(gs.show_message(m));
    CHECK(gs.message_dialog() == "IDD_DIALOG_BOX2");
    const GuiDialog* mb = env.gui.find("IDD_DIALOG_BOX2");
    CHECK(mb && mb->get("IDC_CAPTION")->text == U"Leave the battle?" && mb->get("IDC_DIALOG_BOX_BUTTON_RIGHT")->text == U"No" &&
          mb->get("IDC_USER_TEXT_STRING_1")->visible && !mb->get("IDC_USER_TEXT_STRING_2")->visible);
    gs.update(env.click("IDD_DIALOG_BOX2", "IDC_DIALOG_BOX_BUTTON_RIGHT"), acts, cmds);
    CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::MessageBoxResult && acts[0].tag == "quit?" && acts[0].button == 1);
    CHECK(env.gui.find("IDD_DIALOG_BOX2") == nullptr && gs.message_dialog().empty());
    // Esc -> -1; a 3-button box missing from this script -> false.
    CHECK(gs.show_message(m));
    acts.clear();
    gs.update(env.frame({5, 5}, false, {vk::kEscape}), acts, cmds);
    CHECK(acts.size() == 1 && acts[0].button == -1);
    m.buttons.push_back(U"Cancel");
    CHECK(!gs.show_message(m));

    // Battle end: title from TEXT_VICTORY, losses with counts, invade hidden, countdown, scrolling, continue.
    BattleEndInfo be;
    be.victory = true;
    be.planet = U"Kuat";
    be.time = U"12:34";
    be.bounty = 1500;
    for (int i = 0; i < 15; ++i) be.your_losses.push_back({"i_button_tie.tga", U"TIE " + std::u32string(1, static_cast<char32_t>(U'A' + static_cast<char32_t>(i))), static_cast<uint32_t>(i % 3 + 1)});
    be.enemy_losses = {{"i_button_xwing.tga", U"X-Wing", 4}};
    be.countdown = 9.2f;
    CHECK(gs.show_battle_end(be));
    GuiDialog* bd = env.gui.find(dlg::kBattleEnd);
    if (bd) {  // #1818: keep both columns below the divider even without hero portraits.
        const size_t icon0 = static_cast<size_t>(bd->find("IDC_YOUR_UNIT0")), name0 = static_cast<size_t>(bd->find("IDC_YOUR_UNIT_NAME0"));
        for (const size_t c : {icon0, name0})  // both exactly where the template puts them
            CHECK(std::abs(bd->control_rect(c).max.y - (bd->origin().y - static_cast<float>((*bd)[c].def->y))) < 0.01f);
        CHECK((*bd)[name0].fit_lines == 2);
        CHECK(bd->get("IDC_YOUR_SCROLLBAR")->offset.y == 0.0f);
    }
    {
        BattleEndInfo raw = be;
        raw.planet = U"_Space_Planet_Felucia_01.ted";
        raw.your_heroes = {"i_button_vader.tga"};
        CHECK(gs.show_battle_end(raw));
        GuiDialog* rd = env.gui.find(dlg::kBattleEnd);
        CHECK(rd && rd->get("IDC_BATTLE_END_PLANET_STATIC")->text.empty() && rd->get("IDC_YOUR_UNIT0")->offset.y == 0.0f &&
              rd->get("IDC_ENEMY_UNIT0")->offset.y == 0.0f);
        CHECK(gs.show_battle_end(be));
    }
    CHECK(bd && bd->get("IDC_TITLE_STATIC")->text == U"Victory!" && bd->get("IDC_YOUR_UNIT_NAME0")->text == U"TIE A" &&
          bd->get("IDC_YOUR_UNIT_NAME1")->text == U"TIE B" && bd->get("IDC_ENEMY_UNIT_NAME0")->text == U"X-Wing" &&
          bd->get("IDC_YOUR_UNIT0")->text.empty() && bd->get("IDC_YOUR_UNIT1")->text == U"x2" &&  // the count is on the icon
          bd->get("IDC_ENEMY_UNIT0")->text == U"x4" &&
          bd->get("IDC_YOUR_UNIT0")->image == "i_button_tie.tga" && !bd->get("IDC_LAND_INVADE_BUTTON")->visible &&
          bd->get("IDC_COUNTDOWN_TIMER")->text == U"10" && bd->get("IDC_STATIC_BOUNTY")->text == U"1500" &&
          bd->get("IDC_YOUR_SCROLLBAR")->visible);
    acts.clear();
    gs.update(std::vector<GuiEvent>{event(GuiEvent::Kind::ValueChanged, dlg::kBattleEnd, "IDC_YOUR_SCROLLBAR", 100)}, acts, cmds);
    CHECK(gs.battle_end_offset(false) == 3 && bd->get("IDC_YOUR_UNIT_NAME0")->text == U"TIE D");
    gs.set_countdown(-1.0f);
    CHECK(!bd->get("IDC_COUNTDOWN_TIMER")->visible);
    gs.update(env.click(dlg::kBattleEnd, "IDC_SAVE_REPLAY_BUTTON"), acts, cmds);
    gs.update(env.click(dlg::kBattleEnd, "IDC_CONTINUE_BUTTON"), acts, cmds);
    {  // #465 (docs/re/TACTICAL_HOTKEYS.md "Battle end: Invade System"): both retail openers hide IDC_LAND_INVADE_BUTTON
        CHECK(gs.show_battle_end(be));
        const GuiDialog* id = env.gui.find(dlg::kBattleEnd);
        CHECK(id && !id->get("IDC_LAND_INVADE_BUTTON")->visible);
        std::vector<ScreenAction> inv;  // its own list: the later check reads the two clicks above
        gs.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, dlg::kBattleEnd, "IDC_LAND_INVADE_BUTTON", 0)}, inv, cmds);
        CHECK(inv.empty() && env.gui.find(dlg::kBattleEnd) != nullptr);  // no invade action reaches the host
        gs.update(env.click(dlg::kBattleEnd, "IDC_CONTINUE_BUTTON"), inv, cmds);
        CHECK(inv.size() == 1 && inv[0].kind == ScreenAction::Kind::BattleEndContinue);
    }
    {  // #1491 (0x88fe0 tail): a galactic game's battle returns to the galactic map, a skirmish's exits; full screen both ways
        std::vector<ScreenAction> back;
        BattleEndInfo gal = be;
        gal.return_to_galactic = true;
        CHECK(gs.show_battle_end(gal));
        const GuiDialog* gd = env.gui.find(dlg::kBattleEnd);
        CHECK(gd && gd->options().opaque_backdrop && gd->get("IDC_CONTINUE_BUTTON")->text == U"Return to Galactic Map");
        env.text.add("TEXT_BUTTON_RETURN_TO_GALACTIC", u"Return to Galactic");
        env.text.add("TEXT_BUTTON_CONTINUE", u"Exit");
        CHECK(gs.show_battle_end(gal) && env.gui.find(dlg::kBattleEnd)->get("IDC_CONTINUE_BUTTON")->text == U"Return to Galactic");
        CHECK(gs.show_battle_end(be) && env.gui.find(dlg::kBattleEnd)->get("IDC_CONTINUE_BUTTON")->text == U"Exit");
        gs.update(env.click(dlg::kBattleEnd, "IDC_CONTINUE_BUTTON"), back, cmds);
        CHECK(back.size() == 1 && back[0].kind == ScreenAction::Kind::BattleEndContinue);
    }

    // Playtest 2 t13: auto-resolve results figures. Battle time from seconds (TEXT_BATTLE_TIME without a number is followed by
    // hh:mm:ss; a pattern with %02d takes the parts), bounty through TEXT_SUMMARY_BOUNTY_COLLECTED, loss values and
    // efficiencies only in their own controls. Both headings keep their localized text.
    {
        BattleEndInfo ar;
        ar.victory = true;
        ar.planet = U"Kuat";
        ar.battle_seconds = 3725;
        ar.bounty = 80;
        ar.your_loss_value = 200;
        ar.enemy_loss_value = 500;
        ar.your_efficiency = 71;
        ar.enemy_efficiency = 29;
        CHECK(gs.show_battle_end(ar));
        GuiDialog* d = env.gui.find(dlg::kBattleEnd);
        CHECK(d && d->get("IDC_TIME_STATIC")->text == U"Battle Time: 01:02:05" && d->get("IDC_STATIC_BOUNTY")->text == U"80");
        CHECK(d->get("IDC_YOUR_LOSS_VAL_STATIC")->text == U"$ 200" && d->get("IDC_EFFICIENCY_STATIC")->text == U"71%");
        CHECK(d->get("IDC_STATIC_LOSS1")->text == U"TEXT_YOUR_LOSSES");  // yours: own controls, header untouched
        CHECK(d->get("IDC_STATIC_LOSS2")->text == U"TEXT_ENEMY_LOSSES");
        env.text.add("TEXT_BATTLE_TIME", u"Time %02d:%02d:%02d");
        env.text.add("TEXT_SUMMARY_BOUNTY_COLLECTED", u"Salvage collected: $ %d");
        CHECK(gs.show_battle_end(ar));
        d = env.gui.find(dlg::kBattleEnd);
        CHECK(d->get("IDC_TIME_STATIC")->text == U"Time 01:02:05" && d->get("IDC_STATIC_BOUNTY")->text == U"Salvage collected: $ 80");
        CHECK(d->get("IDC_STATIC_LOSS2")->text == U"TEXT_ENEMY_LOSSES");
        ar.battle_seconds = 59;
        ar.time = U"explicit";  // an explicit time text wins
        CHECK(gs.show_battle_end(ar) && env.gui.find(dlg::kBattleEnd)->get("IDC_TIME_STATIC")->text == U"explicit");
        BattleEndInfo plain;  // nothing computed: the old behaviour (bounty hidden, header untouched)
        plain.time = U"12:34";
        CHECK(gs.show_battle_end(plain));
        d = env.gui.find(dlg::kBattleEnd);
        CHECK(!d->get("IDC_STATIC_BOUNTY")->visible && d->get("IDC_STATIC_LOSS2")->text == U"TEXT_ENEMY_LOSSES");
        CHECK(!d->get("IDC_YOUR_LOSS_VAL_STATIC")->visible && !d->get("IDC_EFFICIENCY_STATIC")->visible);
        gs.close_all();
    }
    CHECK(acts.size() == 2 && acts[0].kind == ScreenAction::Kind::SaveReplay && acts[1].kind == ScreenAction::Kind::BattleEndContinue);
    CHECK(env.gui.find(dlg::kBattleEnd) == nullptr && cmds.empty());

    // Retreat: the only screen click that becomes a command.
    CHECK(gs.show_retreat_confirm());
    acts.clear();
    gs.update(env.click(dlg::kRetreat, "IDC_RETREAT"), acts, cmds);
    CHECK(cmds.size() == 1 && cmds[0] == commands::ev::retreat(true) && acts.size() == 1 &&
          acts[0].kind == ScreenAction::Kind::RetreatConfirmed);
    CHECK(gs.show_retreat_confirm());
    gs.update(env.click(dlg::kRetreat, "IDC_AUTORESOLVE"), acts, cmds);
    CHECK(acts.size() == 2 && acts[1].kind == ScreenAction::Kind::AutoResolve && cmds.size() == 1);

    // Chat: typed text + Enter -> SendChat (team only checked), Esc -> ChatClosed.
    CHECK(gs.open_chat(true) && gs.chat_open());
    acts.clear();
    gs.update(env.frame({5, 5}, false, {}, U"gg wp"), acts, cmds);
    gs.update(env.frame({5, 5}, false, {vk::kReturn}), acts, cmds);
    CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::SendChat && acts[0].text == U"gg wp" && acts[0].team_only);
    CHECK(!gs.chat_open());
    CHECK(gs.open_chat());
    gs.update(env.frame({5, 5}, false, {vk::kEscape}), acts, cmds);
    CHECK(acts.size() == 2 && acts[1].kind == ScreenAction::Kind::ChatClosed);

    // Map selection: double click -> MapSelected.
    const SkirmishMapInfo maps[2] = {{"_SPACE_PLANET_KUAT_01", U"Kuat", 2}, {"_LAND_PLANET_TATOOINE_01", U"Tatooine", 4}};
    CHECK(gs.show_select_map(maps));
    acts.clear();
    gs.update(std::vector<GuiEvent>{event(GuiEvent::Kind::DoubleClicked, dlg::kSelectMap, "IDC_SAVED_MAPS_LIST", 1)}, acts, cmds);
    // the selection is the list control's state (row 0 preselected; the manager selects the row before a double click)
    CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::MapSelected && acts[0].map == "_SPACE_PLANET_KUAT_01");
    acts.clear();
    CHECK(gs.show_select_map(maps));
    env.gui.find(dlg::kSelectMap)->set_selected("IDC_SAVED_MAPS_LIST", 1);
    gs.update(env.click(dlg::kSelectMap, "IDC_LOAD_MAP_BUTTON"), acts, cmds);
    CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::MapSelected && acts[0].map == "_LAND_PLANET_TATOOINE_01");
    // Screens not in this script fail cleanly.
    CHECK(!gs.show_retry());
    {  // #470 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md t12 [H]): one paragraph, wrapped to the list width in white rows;
       // the efficiencies as "%d" with no "%", a missing one as "0%".
        CampaignScoreInfo cs;
        cs.military = 87;
        cs.conquest = -1;
        cs.kill = 0;
        cs.list = {U"The Rebellion has been crushed. With the last of the rebel worlds under Imperial control, the Emperor's "
                   U"rule over the galaxy is absolute, and the remaining pockets of resistance are being hunted down."};
        CHECK(gs.show_campaign_score(cs));
        const GuiDialog* d = env.gui.find(dlg::kCampaignScore);
        const GuiControl* list = d ? d->get("IDC_VICTORY_LIST") : nullptr;
        CHECK(list && list->items.size() > 1 && list->item_text_colors.size() == list->items.size() && list->top == 0);
        for (size_t i = 0; list && i < list->item_text_colors.size(); ++i) CHECK(list->item_text_colors[i] == (Rgba8{255, 255, 255, 255}));
        CHECK(d && d->get("IDC_MILITARY_EFFICIENCY_STATIC")->text == U"87" && d->get("IDC_CONQUEST_EFFICIENCY_STATIC")->text == U"0%" &&
              d->get("IDC_KILL_EFFICIENCY_STATIC")->text == U"0");
        std::printf("campaign score: the paragraph wraps to %zu white rows; 87 / 0%% / 0\n", list ? list->items.size() : size_t{0});
        gs.close_all();
    }
    for (int k = 0; k < 13; ++k) std::printf("%s%s", k ? " " : "screen actions: ", screen_action_name(static_cast<ScreenAction::Kind>(k)));
    std::printf("\n");
}

// ---- advanced video options in the options flow -------------------------------------------------------------------
// #2272: Esc on a dialog that ends a battle or a session, through the handlers in the host's order. The front end must leave
// the dialogs of the others alone.
void test_escape_of_session_dialogs() {
    Env env;
    env.script.merge(R"(
IDD_RETRY_DIALOG DIALOGEX 0, 0, 200, 80
STYLE DS_SETFONT | WS_POPUP
FONT 8, "MS Sans Serif", 0, 0, 0x0
BEGIN
    DEFPUSHBUTTON   "Retry",IDC_RETRY_BUTTON,10,50,60,20
    PUSHBUTTON      "Quit",IDC_QUIT_BUTTON,120,50,60,20
END
)");
    FrontEnd fe;
    fe.init(env.gui, {}, {});
    GameScreens gs;
    gs.init(env.gui);
    std::vector<MenuAction> menu;
    std::vector<ScreenAction> acts;
    std::vector<commands::EventData> cmds;
    const auto escape = [&] {
        menu.clear();
        acts.clear();
        env.frame({5, 5}, false);
        const std::vector<GuiEvent> events = env.frame({5, 5}, false, {vk::kEscape});
        fe.update(events, InputFrame{}, menu);
        gs.update(events, acts, cmds);
        return menu.empty() && cmds.empty();
    };
    using K = ScreenAction::Kind;
    CHECK(gs.show_battle_end({}) && escape());  // 0x88af0: the results' Esc is Continue
    CHECK(acts.size() == 1 && acts[0].kind == K::BattleEndContinue && !env.gui.top());
    CHECK(gs.show_campaign_score({}) && escape());  // 0x93fc0: the score's Esc is its Quit button
    CHECK(acts.size() == 1 && acts[0].kind == K::CampaignScoreClosed && !env.gui.top());
    CHECK(gs.show_retry() && escape());  // 0xdcc40: the retry question waits for a button
    CHECK(acts.empty() && env.gui.find(dlg::kRetry));
    gs.update(env.click(dlg::kRetry, "IDC_QUIT_BUTTON"), acts, cmds);
    CHECK(acts.size() == 1 && acts[0].tag == "retry" && acts[0].button == 1 && !env.gui.top());
    CHECK(gs.show_retreat_confirm() && escape());
    CHECK(acts.size() == 1 && acts[0].kind == K::RetreatCancelled && !env.gui.top());
    MessageBoxSpec box;  // the front end asks its tutorial question in the same dialog
    box.tag = "tutorial_quit";
    box.buttons = {U"Yes", U"No"};
    CHECK(gs.show_message(box) && escape());
    CHECK(acts.size() == 1 && acts[0].tag == "tutorial_quit" && acts[0].button == -1 && !env.gui.top());
}

void test_advanced_video() {
    Env env;
    CHECK(env.script.extend(kPortDialogExtensionsRc));
    FrontEnd fe;
    MenuProviders p;
    AdvancedVideoSettings cur;
    cur.particle = 40;
    cur.mesh = 55;  // an older profile's slider value: High's range, not High's own value
    cur.bloom = false;
    p.advanced_video = [&] { return cur; };
    fe.init(env.gui, {}, p);
    // [port: Gabriel] Display / Graphics split: the options menu's Graphics button opens it; the Video button is Display.
    const GuiDialog* options = env.gui.open("IDD_MAIN_OPTIONS_DIALOG");
    CHECK(options && options->get("IDC_PORT_MAIN_OPTIONS_GRAPHICS")->text == U"Graphics");
    std::vector<MenuAction> acts;
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_MAIN_OPTIONS_DIALOG", "IDC_PORT_MAIN_OPTIONS_GRAPHICS")}, InputFrame{}, acts);
    CHECK(fe.top() == "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG");
    GuiDialog* d = env.gui.top();
    CHECK(d && d->get("IDC_PORT_PARTICLE_DETAIL")->selected == 1 && d->get("IDC_PORT_MESH_DETAIL")->selected == 2 && !d->get("IDC_BLOOM")->checked);
    if (!d) return;
    CHECK(!d->get("IDC_PARTICLE_DETAIL_SLIDER")->visible);  // the list took the slider's place
    d->set_selected("IDC_PORT_PARTICLE_DETAIL", 2);
    d->set_checked("IDC_BLOOM", true);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_OK")}, InputFrame{}, acts);
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::ApplyAdvancedVideo && acts[0].advanced.particle == kLevels4[2].value &&
          acts[0].advanced.bloom && acts[0].advanced.shader == 100);
    CHECK(acts[0].advanced.mesh == 55);  // a list left on its level keeps the stored value
    CHECK(fe.top() == "IDD_MAIN_OPTIONS_DIALOG");
}

// ---- t12 (playtest 3): "keep these settings?" after a resolution change ------------------------------------------
void test_resolution_confirm() {
    Env env;
    env.text.add("TEXT_RESOLUTION_CHANGED_CONFIRMATION", u"Your screen resolution has been changed.  Do you want to keep these settings?");
    env.text.add("TEXT_REVERTING_IN_X_SECONDS", u"Reverting in %d seconds.");
    env.text.add("TEXT_BUTTON_YES", u"Yes");
    env.text.add("TEXT_BUTTON_NO", u"No");
    FrontEnd fe;
    MenuProviders p;
    VideoSettings cur;  // what the host reports: the mode in use
    cur.resolutions = {U"800 x 600 (60Hz)", U"1280 x 720 (60Hz)", U"1920 x 1080 (60Hz)", U"2560 x 1440 (144Hz)"};
    cur.resolution = 1;
    p.video = [&] { return cur; };
    fe.init(env.gui, {}, p);
    std::vector<MenuAction> acts;
    InputFrame raw;
    raw.time = 100.0;
    auto open_video = [&] {
        env.gui.close_all();
        fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_MAIN_OPTIONS_DIALOG", "IDC_MAIN_OPTIONS_VIDEO")}, raw, acts);
        return env.gui.top();
    };
    auto click_video = [&](const char* id, int32_t pick) {
        GuiDialog* v = env.gui.find("IDD_VIDEO_OPTIONS_DIALOG");
        if (v) v->set_selected("IDC_RESOLUTION_LIST", pick);
        acts.clear();
        fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_VIDEO_OPTIONS_DIALOG", id)}, raw, acts);
    };
    auto line2 = [&]() -> std::u32string {
        const GuiDialog* c = env.gui.find("IDD_DIALOG_BOX2_CENTERED");
        return c ? c->get("IDC_USER_TEXT_STRING_2")->text : std::u32string();
    };

    GuiDialog* d = open_video();
    CHECK(fe.top() == "IDD_VIDEO_OPTIONS_DIALOG" && d && d->get("IDC_RESOLUTION_LIST")->selected == 1);
    // Applying the mode already in use asks nothing.
    click_video("IDC_APPLY", 1);
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::ApplyVideo && !acts[0].video.unconfirmed && !fe.resolution_confirm_open());

    // A new resolution: applied tentatively, the box opens with the sentence, the buttons and a 15 s countdown.
    click_video("IDC_APPLY", 3);
    CHECK(acts.size() == 1 && acts[0].video.resolution == 3 && acts[0].video.unconfirmed);
    CHECK(fe.resolution_confirm_open() && fe.top() == "IDD_DIALOG_BOX2_CENTERED");
    const GuiDialog* c = env.gui.top();
    CHECK(c->get("IDC_USER_TEXT_STRING_1")->text == U"Your screen resolution has been changed.  Do you want to keep these settings?" &&
          c->get("IDC_DIALOG_BOX_BUTTON_LEFT")->text == U"Yes" && c->get("IDC_DIALOG_BOX_BUTTON_RIGHT")->text == U"No" &&
          !c->get("IDC_USER_TEXT_STRING_3")->visible);
    CHECK(line2() == U"Reverting in 15 seconds." && std::fabs(fe.resolution_confirm_remaining() - kResolutionConfirmSeconds) < 1e-9);
    // The countdown follows the frame clock and sends nothing while it runs.
    acts.clear();
    raw.time = 105.2;
    fe.update({}, raw, acts);
    CHECK(acts.empty() && line2() == U"Reverting in 10 seconds." && fe.resolution_confirm_open());
    raw.time = 114.9;
    fe.update({}, raw, acts);
    CHECK(acts.empty() && line2() == U"Reverting in 1 seconds.");
    // Timeout: the previous resolution is applied again (confirmed, so the host stores it); the Apply dialog shows it selected.
    raw.time = 115.0;
    fe.update({}, raw, acts);
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::ApplyVideo && acts[0].video.resolution == 1 && !acts[0].video.unconfirmed);
    CHECK(!fe.resolution_confirm_open() && fe.top() == "IDD_VIDEO_OPTIONS_DIALOG" &&
          env.gui.top()->get("IDC_RESOLUTION_LIST")->selected == 1);

    // Yes keeps: the same settings again, confirmed; the dialog closes and stays closed.
    raw.time = 200.0;
    click_video("IDC_APPLY", 2);
    CHECK(acts.size() == 1 && acts[0].video.unconfirmed && fe.resolution_confirm_open());
    acts.clear();
    raw.time = 201.0;
    fe.update(env.click("IDD_DIALOG_BOX2_CENTERED", "IDC_DIALOG_BOX_BUTTON_LEFT"), raw, acts);
    CHECK(acts.size() == 1 && acts[0].video.resolution == 2 && !acts[0].video.unconfirmed && !fe.resolution_confirm_open() &&
          fe.top() == "IDD_VIDEO_OPTIONS_DIALOG");
    cur.resolution = 2;  // the host now reports the kept mode
    acts.clear();
    raw.time = 230.0;
    fe.update({}, raw, acts);
    CHECK(acts.empty());  // the old deadline is gone

    // No reverts at once. OK closes the video dialog first; the box then sits over the options.
    open_video();
    raw.time = 300.0;
    click_video("IDC_OK", 0);
    CHECK(acts.size() == 1 && acts[0].video.resolution == 0 && acts[0].video.unconfirmed && fe.top() == "IDD_DIALOG_BOX2_CENTERED" &&
          env.gui.find("IDD_VIDEO_OPTIONS_DIALOG") == nullptr);
    acts.clear();
    raw.time = 302.0;
    fe.update(env.click("IDD_DIALOG_BOX2_CENTERED", "IDC_DIALOG_BOX_BUTTON_RIGHT"), raw, acts);
    CHECK(acts.size() == 1 && acts[0].video.resolution == 2 && !acts[0].video.unconfirmed && !fe.resolution_confirm_open() &&
          env.gui.find("IDD_DIALOG_BOX2_CENTERED") == nullptr);

    // Esc is No.
    open_video();
    raw.time = 400.0;
    click_video("IDC_APPLY", 3);
    CHECK(fe.resolution_confirm_open());
    acts.clear();
    raw.time = 401.0;
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Cancel, "IDD_DIALOG_BOX2_CENTERED", "")}, raw, acts);
    CHECK(acts.size() == 1 && acts[0].video.resolution == 2 && !acts[0].video.unconfirmed && !fe.resolution_confirm_open() &&
          fe.top() == "IDD_VIDEO_OPTIONS_DIALOG");
    // Other settings travel with the answer: only the resolution is rolled back.
    cur.vsync = true;
    raw.time = 500.0;
    GuiDialog* v = env.gui.top();
    v->set_selected("IDC_PORT_VSYNC_MODE", 1);
    click_video("IDC_APPLY", 0);
    CHECK(acts.size() == 1 && acts[0].video.vsync);
    acts.clear();
    raw.time = 600.0;
    fe.update({}, raw, acts);
    CHECK(acts.size() == 1 && acts[0].video.resolution == 2 && acts[0].video.vsync);
}

// ---- t47: port strings take the pseudo-localization path; the shipped sliders and their end captions give way to the lists ------
void test_video_port_text() {
    Env env;
    env.text.add("TEXT_OFF", u"Aus");  // #45 t08: the frame cap's Off is retail's TEXT_OFF
    env.text.pseudo_localize_all();
    CHECK(env.script.extend(kPortDialogExtensionsRc));
    CHECK(env.script.extend(R"RC(
IDD_VIDEO_OPTIONS_DIALOG DIALOGEX 0, 0, 570, 454
BEGIN
    LTEXT           "TEXT_ANTI_ALIASING",IDC_ANTI_ALIAS_STATIC,41,245,146,21
    LTEXT           "TEXT_DETAIL_LEVEL",IDC_STATIC,41,271,146,21
    LTEXT           "TEXT_OFF",IDC_ANTI_ALIAS_OFF_STATIC,190,246,63,21
    LTEXT           "TEXT_MAX",IDC_STATIC,517,271,47,21
END
)RC"));
    FrontEnd fe;
    MenuProviders p;
    VideoSettings cur;
    cur.display_info = U"160 Hz";
    p.video = [&] { return cur; };
    fe.init(env.gui, {}, p);
    std::vector<MenuAction> acts;
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_MAIN_OPTIONS_DIALOG", "IDC_MAIN_OPTIONS_VIDEO")}, InputFrame{}, acts);
    GuiDialog* d = fe.top() == "IDD_VIDEO_OPTIONS_DIALOG" ? env.gui.top() : nullptr;
    CHECK(d != nullptr);
    if (!d) return;
    auto pseudo = [](const char32_t* s) {
        std::u16string u;
        for (; *s; ++s) u.push_back(static_cast<char16_t>(*s));
        return utf16_to_utf32(pseudo_localize(u));
    };
    CHECK(d->get("IDC_PORT_VSYNC_MODE_TEXT")->text == pseudo(U"V-Sync Mode") && d->get("IDC_PORT_FRAME_CAP_TEXT")->text == pseudo(U"Frame Rate Cap"));
    CHECK(d->get("IDC_PORT_VSYNC_MODE")->items[1] == pseudo(U"Standard (FIFO)") && d->get("IDC_PORT_FRAME_CAP")->items[1] == pseudo(U"Display refresh rate"));
    CHECK(d->get("IDC_PORT_DISPLAY_INFO")->text == pseudo(U"160 Hz"));
    CHECK(d->get("IDC_PORT_FRAME_CAP")->items[0] == pseudo(U"Aus"));
    {
        const std::u32string cap = utf8_to_utf32(std::to_string(d->get("IDC_PORT_FRAME_CAP_SLIDER")->value) + " fps");
        CHECK(d->get("IDC_PORT_FRAME_CAP_VALUE")->text == pseudo(cap.c_str()));
    }
    // [port: Gabriel] Display / Graphics split: the Anti-Aliasing and Detail Level rows (titles, sliders, end captions) and the
    // Advanced button are gone from Display; Gamma and the rows under it move up into Anti-Aliasing's place.
    CHECK(!d->get("IDC_ANTI_ALIAS_SLIDER")->visible && !d->get("IDC_DETAIL_LEVEL_SLIDER")->visible && !d->get("IDC_ANTI_ALIAS_OFF_STATIC")->visible &&
          !d->get("IDC_ANTI_ALIAS_STATIC")->visible && !d->get("IDC_ADVANCED")->visible);
    CHECK(d->get("IDC_GAMMA_SLIDER")->visible && d->get("IDC_GAMMA_SLIDER")->offset.y == 51.0f && !d->get("IDC_VSYNC_ENABLED")->visible &&
          d->get("IDC_RESOLUTION_LIST")->offset.y == 0.0f && d->get("IDC_OK")->offset.y == 0.0f);
    size_t shown = 0;
    for (size_t i = 0; i < d->size(); ++i) {
        const GuiControl& c = (*d)[i];
        if (c.def && c.def->y >= 240 && c.def->y < 290 && c.visible) ++shown;
    }
    CHECK(shown == 0);
}

// ---- [port: Gabriel] V-sync mode combo and display line added to the video dialog ----------------------------------
void test_video_vsync_mode() {
    Env env;
    const size_t before = env.script.find("IDD_VIDEO_OPTIONS_DIALOG")->controls.size();
    CHECK(env.script.extend(kPortDialogExtensionsRc) && env.script.warnings.empty());
    const RcDialog* rd = env.script.find("IDD_VIDEO_OPTIONS_DIALOG");
    CHECK(rd && rd->controls.size() == before + 12 && rd->find("IDC_ADVANCED") >= 0 && rd->find("IDC_PORT_VSYNC_MODE") >= 0 &&
          rd->w == 570 && rd->has_style("DS_CENTER"));  // the shipped header is kept
    FrontEnd fe;
    MenuProviders p;
    VideoSettings cur;
    cur.vsync_mode = VsyncMode::Mailbox;
    cur.display_info = U"160 Hz, Mailbox";
    cur.frame_cap = 144;
    p.video = [&] { return cur; };
    fe.init(env.gui, {}, p);
    std::vector<MenuAction> acts;
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_MAIN_OPTIONS_DIALOG", "IDC_MAIN_OPTIONS_VIDEO")}, InputFrame{}, acts);
    GuiDialog* d = fe.top() == "IDD_VIDEO_OPTIONS_DIALOG" ? env.gui.top() : nullptr;
    CHECK(d && d->get("IDC_PORT_VSYNC_MODE")->selected == 2 && d->get("IDC_PORT_VSYNC_MODE")->items.size() == kVsyncModeCount + 1 &&
          d->get("IDC_PORT_DISPLAY_INFO")->text == U"160 Hz, Mailbox" && d->get("IDC_PORT_FRAME_CAP")->selected == kFrameCapRowCustom &&
          d->get("IDC_PORT_FRAME_CAP")->items.size() == 3 && d->get("IDC_PORT_FRAME_CAP")->items[1] == U"Display refresh rate" &&
          d->get("IDC_PORT_FRAME_CAP")->items[2] == U"Custom");
    if (!d) return;
    // [port: Gabriel 2026-11-13] the custom frame cap is a slider (20 .. 500 fps) under the list, its value beside it.
    CHECK(d->get("IDC_PORT_FRAME_CAP_SLIDER")->value == 144 && d->get("IDC_PORT_FRAME_CAP_SLIDER")->range_min == kFrameCapCustomMin &&
          d->get("IDC_PORT_FRAME_CAP_SLIDER")->range_max == kFrameCapCustomMax && d->get("IDC_PORT_FRAME_CAP_VALUE")->text == U"144 fps");
    // U9 (Gabriel 2026-11-13): the mode list is the one v-sync setting; the shipped check box is hidden.
    auto changed = [&](GuiEvent::Kind k, const char* id, int32_t value) {
        GuiEvent e = event(k, "IDD_VIDEO_OPTIONS_DIALOG", id);
        e.value = value;
        fe.update(std::vector<GuiEvent>{e}, InputFrame{}, acts);
    };
    CHECK(d->get("IDC_PORT_VSYNC_MODE")->items[0] == U"Off (no v-sync)" && !d->get("IDC_VSYNC_ENABLED")->visible);
    d->set_selected("IDC_PORT_VSYNC_MODE", 1);
    changed(GuiEvent::Kind::SelectionChanged, "IDC_PORT_VSYNC_MODE", 1);
    CHECK(acts.empty());
    // U8: the value beside the Gamma slider follows it. Anti-Aliasing and Detail Level are on the Graphics page now.
    CHECK(d->get("IDC_PORT_GAMMA_VALUE")->text == U"50");
    changed(GuiEvent::Kind::ValueChanged, "IDC_GAMMA_SLIDER", 80);
    CHECK(d->get("IDC_PORT_GAMMA_VALUE")->text == U"80");
    CHECK(d->get("IDC_PORT_ANTI_ALIASING") == nullptr && d->get("IDC_PORT_DETAIL_LEVEL") == nullptr);
    // [port: Gabriel] Display Mode (Fullscreen / Borderless fullscreen / Windowed) and UI Scale (100 .. 500 %) lists.
    CHECK(d->get("IDC_PORT_WINDOW_MODE")->items.size() == kWindowModeCount && d->get("IDC_PORT_WINDOW_MODE")->selected == 0 &&
          d->get("IDC_PORT_WINDOW_MODE")->items[1] == U"Borderless fullscreen");
    CHECK(d->get("IDC_PORT_UI_SCALE")->items.size() == std::size(kUiScaleChoices) && d->get("IDC_PORT_UI_SCALE")->selected == 0 &&
          d->get("IDC_PORT_UI_SCALE")->items.back() == U"500 %");
    d->set_selected("IDC_PORT_WINDOW_MODE", 1);
    d->set_selected("IDC_PORT_UI_SCALE", 4);
    // Apply leaves the dialog open: the status line picks up the mode the host switched to on the next frame.
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_VIDEO_OPTIONS_DIALOG", "IDC_APPLY")}, InputFrame{}, acts);
    CHECK(acts.size() == 1 && acts[0].video.vsync && acts[0].video.vsync_mode == VsyncMode::Fifo);
    CHECK(acts[0].video.window_mode == WindowMode::Borderless && acts[0].video.ui_scale == 200 && acts[0].video.frame_cap == 144);
    acts.clear();
    // Off, then moving the slider: the list goes back to Custom and Apply takes the slider's value.
    d->set_selected("IDC_PORT_FRAME_CAP", kFrameCapRowOff);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_VIDEO_OPTIONS_DIALOG", "IDC_APPLY")}, InputFrame{}, acts);
    CHECK(acts.size() == 1 && acts[0].video.frame_cap == 0);
    acts.clear();
    d->set_value("IDC_PORT_FRAME_CAP_SLIDER", 237);
    changed(GuiEvent::Kind::ValueChanged, "IDC_PORT_FRAME_CAP_SLIDER", 237);
    CHECK(d->get("IDC_PORT_FRAME_CAP")->selected == kFrameCapRowCustom && d->get("IDC_PORT_FRAME_CAP_VALUE")->text == U"237 fps");
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_VIDEO_OPTIONS_DIALOG", "IDC_APPLY")}, InputFrame{}, acts);
    CHECK(acts.size() == 1 && acts[0].video.frame_cap == 237);
    cur.display_info = U"160 Hz, FIFO";
    acts.clear();
    fe.update({}, InputFrame{}, acts);
    CHECK(acts.empty() && d->get("IDC_PORT_DISPLAY_INFO")->text == U"160 Hz, FIFO");
    // Off: v-sync goes off and the mode stays remembered.
    d->set_selected("IDC_PORT_VSYNC_MODE", 0);
    changed(GuiEvent::Kind::SelectionChanged, "IDC_PORT_VSYNC_MODE", 0);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_VIDEO_OPTIONS_DIALOG", "IDC_APPLY")}, InputFrame{}, acts);
    CHECK(acts.size() == 1 && !acts[0].video.vsync && acts[0].video.vsync_mode == VsyncMode::Mailbox);
    acts.clear();
    d->set_selected("IDC_PORT_VSYNC_MODE", 1);
    changed(GuiEvent::Kind::SelectionChanged, "IDC_PORT_VSYNC_MODE", 1);
    d->set_selected("IDC_PORT_FRAME_CAP", kFrameCapRowDisplay);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_VIDEO_OPTIONS_DIALOG", "IDC_OK")}, InputFrame{}, acts);
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::ApplyVideo && acts[0].video.vsync && acts[0].video.vsync_mode == VsyncMode::Fifo &&
          acts[0].video.frame_cap == kFrameCapDisplay);
}

// ---- QA U10 / D8 / D10: list scrolling, the port combos' font, one check box size, the port dialogs' layout ---------
void test_options_polish() {
    Env env;
    CHECK(env.script.merge(kPortDialogsRc) && env.script.extend(kPortDialogExtensionsRc) && env.script.warnings.empty());
    FrontEnd fe;
    MenuProviders p;
    VideoSettings cur;
    for (int32_t i = 0; i < 40; ++i) cur.resolutions.push_back(std::u32string(U"mode ") + static_cast<char32_t>(0x61 + i % 26));
    cur.resolution = 38;
    p.video = [&] { return cur; };
    fe.init(env.gui, {}, p);
    std::vector<MenuAction> acts;
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_MAIN_OPTIONS_DIALOG", "IDC_MAIN_OPTIONS_VIDEO")}, InputFrame{}, acts);
    GuiDialog* v = env.gui.find("IDD_VIDEO_OPTIONS_DIALOG");
    CHECK(v != nullptr);
    if (!v) return;
    // A mode at the end of the list opens with a full list, not with empty rows under the last mode, and is visible.
    const GuiControl* list = v->get("IDC_RESOLUTION_LIST");
    CHECK(list->top > 0 && list->top <= list->selected && list->top < 38 - 3);
    CHECK(env.gui.scroll_list_to(*v, "IDC_RESOLUTION_LIST", 1000) && list->top < 40 - 1 && list->top > 0);
    const int32_t last_top = list->top;
    CHECK(env.gui.scroll_list_to(*v, "IDC_RESOLUTION_LIST", -5) && list->top == 0);
    CHECK(env.gui.scroll_list_to(*v, "IDC_RESOLUTION_LIST", last_top - 1) && list->top == last_top - 1);
    CHECK(!env.gui.scroll_list_to(*v, "IDC_ADVANCED", 1));
    // The combos the port adds take the caption font; a shipped combo would keep the skin's.
    CHECK(v->get("IDC_PORT_VSYNC_MODE")->ui_font && v->get("IDC_PORT_FRAME_CAP")->ui_font);
    CHECK(env.gui.control_font(*v, static_cast<size_t>(v->find("IDC_PORT_VSYNC_MODE"))) ==
          env.gui.control_font(*v, static_cast<size_t>(v->find("IDC_PORT_VSYNC_MODE_TEXT"))));
    // Graphics: check rows run up to the combo column, captions clear of their combos, Title Case.
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_MAIN_OPTIONS_DIALOG", "IDC_PORT_MAIN_OPTIONS_GRAPHICS")}, InputFrame{}, acts);
    GuiDialog* a = env.gui.find("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG");
    CHECK(a != nullptr);
    if (!a) return;
    for (const char* id : {"IDC_BLOOM", "IDC_PORT_AMBIENT_OCCLUSION"}) {  // the checks this test script has
        const int32_t k = a->find(id);
        CHECK(k >= 0);
        if (k >= 0) CHECK(std::fabs(a->control_rect(static_cast<size_t>(k)).width() - 215.0f) < 0.01f);
    }
    CHECK(a->get("IDC_PORT_AMBIENT_OCCLUSION")->text == U"Ambient Occlusion");
    CHECK(a->get("IDC_PORT_PARTICLE_DETAIL")->ui_font && a->get("IDC_PORT_ANISOTROPY")->ui_font && a->get("IDC_PORT_ANTI_ALIASING")->ui_font &&
          a->get("IDC_PORT_DETAIL_LEVEL")->ui_font);
    for (const auto& [caption, combo] : {std::pair{"IDC_PORT_ANISOTROPY_TEXT", "IDC_PORT_ANISOTROPY"}, std::pair{"IDC_PORT_RENDER_SCALE_TEXT", "IDC_PORT_RENDER_SCALE"}}) {
        const GuiRect cap = a->control_rect(static_cast<size_t>(a->find(caption)));
        const GuiRect box = a->control_rect(static_cast<size_t>(a->find(combo)));
        CHECK(cap.min.y >= box.max.y && cap.height() == 18.0f);
    }
    // Camera Controls (#1523): the shipped title control (gold header font), both key columns the same width.
    env.gui.close_all();
    const GuiDialog* c = env.gui.open(kPortControlsDialog);
    CHECK(c != nullptr);
    if (!c) return;
    const GuiControl* title = c->get("IDC_STATIC_MEDIUM");
    CHECK(title && title->text == U"Camera Controls");
    const auto column = [&](const char* id) { return c->control_rect(static_cast<size_t>(c->find(id))); };
    CHECK(column("IDC_EDIT_PORT_PAUSE").width() == column("IDC_EDIT_PORT_SCROLL_UP").width() &&
          column("IDC_EDIT_PORT_PAUSE").min.x == column("IDC_EDIT_PORT_SCROLL_UP").min.x);
}

// ---- [port: Gabriel] Graphics page: quality preset, the seven lists, anti-aliasing, anisotropy, render scale, AO ----------
void test_advanced_video_port() {
    Env env;
    const size_t before = env.script.find("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG")->controls.size();
    CHECK(env.script.extend(kPortDialogExtensionsRc) && env.script.warnings.empty());
    const RcDialog* rd = env.script.find("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG");
    CHECK(rd && rd->controls.size() == before + 20 && rd->find("IDC_BLOOM") >= 0 && rd->find("IDC_PORT_AMBIENT_OCCLUSION") >= 0 &&
          rd->find("IDC_PORT_WATER_DETAIL") >= 0 && rd->find("IDC_PORT_ANTI_ALIASING") >= 0 && rd->find("IDC_PORT_DETAIL_LEVEL") >= 0);
    // Display / Graphics split: anti-aliasing and the detail level are on the Graphics page only.
    CHECK(env.script.find("IDD_VIDEO_OPTIONS_DIALOG")->find("IDC_PORT_ANTI_ALIASING") < 0 &&
          env.script.find("IDD_VIDEO_OPTIONS_DIALOG")->find("IDC_PORT_DETAIL_LEVEL") < 0);
    // The shipped Auto Detect button (in the real GUIDialogs.rc), so the test can see it hidden.
    CHECK(env.script.extend(R"RC(
IDD_ADVANCED_VIDEO_OPTIONS_DIALOG DIALOGEX 0, 0, 570, 454
BEGIN
    PUSHBUTTON      "TEXT_AUTO_DETECT",IDC_AUTO_DETECT,41,300,60,14
END
)RC"));
    FrontEnd fe;
    MenuProviders p;
    AdvancedVideoSettings cur;
    cur.anisotropy = 8;
    cur.mesh = 55;
    VideoSettings applied;
    applied.resolutions = {U"1280 x 720", U"1920 x 1080"};
    applied.resolution = 1;
    applied.anti_alias = kAaMsaa4;
    applied.detail = advanced_detail_level(cur);
    p.advanced_video = [&] { return cur; };
    p.video = [&] { return applied; };
    // #45 t08: a German table's TEXT_OFF / TEXT_LOW / TEXT_HIGH name those levels; the rest are the port's English.
    env.text.add("TEXT_OFF", u"Aus");
    env.text.add("TEXT_LOW", u"Niedrig");
    env.text.add("TEXT_HIGH", u"Hoch");
    fe.init(env.gui, {}, p);
    std::vector<MenuAction> acts;
    const auto click = [&](const char* dialog, const char* id) { fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, dialog, id)}, InputFrame{}, acts); };
    env.gui.open("IDD_MAIN_OPTIONS_DIALOG");
    click("IDD_MAIN_OPTIONS_DIALOG", "IDC_PORT_MAIN_OPTIONS_GRAPHICS");
    GuiDialog* d = fe.top() == "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG" ? env.gui.top() : nullptr;
    CHECK(d != nullptr);
    if (!d) return;
    const auto changed = [&](const char* id, int32_t row) {
        d->set_selected(id, row);
        GuiEvent e = event(GuiEvent::Kind::SelectionChanged, "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", id);
        e.value = row;
        fe.update(std::vector<GuiEvent>{e}, InputFrame{}, acts);
    };
    // One anti-aliasing list of modes ([port: Gabriel 2026-11-13] Off, SMAA, TAA, MSAA 2x / 4x / 8x), and the quality the
    // options make (mesh 55 is High's range).
    GuiControl* aa = d->get("IDC_PORT_ANTI_ALIASING");
    GuiControl* quality = d->get("IDC_PORT_DETAIL_LEVEL");
    CHECK(aa->selected == 4 && aa->items.size() == std::size(kAntiAliasChoices) && quality->selected == static_cast<int32_t>(kQualityCustom) &&
          quality->items.size() == kQualityCount + 1 && quality->items.back() == U"Custom" && aa->ui_font && quality->ui_font);
    CHECK(aa->items[0] == U"Aus" && aa->items[1] == U"SMAA" && quality->items[0] == U"Niedrig" && quality->items[1] == U"Medium" &&
          quality->items[2] == U"Hoch" && quality->items[3] == U"Ultra" && d->get("IDC_PORT_UPSCALER")->items[0] == U"Aus");
    // Untouched anti-aliasing sends nothing for it; a moved list sends an ApplyVideo with the display settings in force.
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::ApplyAdvancedVideo);
    acts.clear();
    aa->selected = 1;
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts.size() == 2 && acts[0].kind == MenuAction::Kind::ApplyVideo && acts[0].video.anti_alias == kAaSmaa && acts[0].video.resolution == 1 &&
          !acts[0].video.detail_picked && !acts[0].video.unconfirmed && acts[1].kind == MenuAction::Kind::ApplyAdvancedVideo && !fe.resolution_confirm_open());
    applied.anti_alias = kAaSmaa;  // the host stored it
    aa->selected = 2;
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts[acts.size() - 2].kind == MenuAction::Kind::ApplyVideo && acts[acts.size() - 2].video.anti_alias == kAaTaa);
    applied.anti_alias = kAaTaa;
    aa->selected = 0;
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts[acts.size() - 2].kind == MenuAction::Kind::ApplyVideo && acts[acts.size() - 2].video.anti_alias == kAaOff);
    applied.anti_alias = kAaOff;
    // [port: Gabriel 2026-11-13] Upscaler and Upscaler Quality: lists of their own beside Anti-aliasing. Off greys Quality out;
    // FSR greys Anti-aliasing and Render Scale out (FSR does both jobs). A change sends one ApplyVideo with all three.
    GuiControl* up = d->get("IDC_PORT_UPSCALER");
    GuiControl* uq = d->get("IDC_PORT_UPSCALE_QUALITY");
    CHECK(up && uq && up->items.size() == std::size(kUpscalerChoices) && up->items[1] == U"AMD FSR" && up->items[2] == U"Intel XeSS" &&
          uq->items[1] == U"Quality" && up->selected == 0 &&
          uq->items.size() == std::size(kUpscaleQualityChoices) && uq->selected == kUpscaleQuality && up->ui_font && uq->ui_font);
    CHECK(!uq->enabled && !d->get("IDC_PORT_UPSCALE_QUALITY_TEXT")->enabled && aa->enabled && d->get("IDC_PORT_RENDER_SCALE")->enabled);
    changed("IDC_PORT_UPSCALER", 2);  // XeSS: its ratios
    CHECK(uq->enabled && uq->items[1] == U"Quality (1.7x)" && uq->items[3] == U"Performance (2.3x)" && !aa->enabled);
    changed("IDC_PORT_UPSCALER", 1);
    CHECK(uq->items[1] == U"Quality (1.5x)" && uq->items[3] == U"Performance (2x)" && uq->selected == kUpscaleQuality);
    CHECK(uq->enabled && d->get("IDC_PORT_UPSCALE_QUALITY_TEXT")->enabled && !aa->enabled && !d->get("IDC_PORT_ANTI_ALIASING_TEXT")->enabled &&
          !d->get("IDC_PORT_RENDER_SCALE")->enabled && !d->get("IDC_PORT_RENDER_SCALE_TEXT")->enabled);
    uq->selected = kUpscalePerformance;
    acts.clear();
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts.size() == 2 && acts[0].kind == MenuAction::Kind::ApplyVideo && acts[0].video.upscaler == kUpscalerFsr &&
          acts[0].video.upscale_quality == kUpscalePerformance && acts[0].video.anti_alias == kAaOff && acts[0].video.resolution == 1);
    applied.upscaler = kUpscalerFsr;  // the host stored it
    applied.upscale_quality = kUpscalePerformance;
    acts.clear();
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::ApplyAdvancedVideo);
    changed("IDC_PORT_UPSCALER", 0);
    CHECK(!uq->enabled && aa->enabled && d->get("IDC_PORT_RENDER_SCALE")->enabled);
    acts.clear();
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts.size() == 2 && acts[0].video.upscaler == kUpscalerOff && acts[0].video.upscale_quality == kUpscalePerformance);
    applied.upscaler = kUpscalerOff;
    acts.clear();
    // A list per option on the level the stored value is in, the shipped sliders hidden, anisotropy and AO as before.
    const struct {
        const char* id;
        size_t items;
        int32_t selected;
    } expect[] = {{"IDC_PORT_PARTICLE_DETAIL", 4, 3}, {"IDC_PORT_MESH_DETAIL", 4, 2},   {"IDC_PORT_TEXTURE_DETAIL", 3, 2},
                  {"IDC_PORT_WATER_DETAIL", 3, 2},    {"IDC_PORT_SHADER_DETAIL", 4, 3}, {"IDC_PORT_SHADOW_DETAIL", 4, 3},
                  {"IDC_PORT_ENVIRONMENT_DETAIL", 4, 3}};
    for (const auto& e : expect) CHECK(d->get(e.id)->items.size() == e.items && d->get(e.id)->selected == e.selected);
    CHECK(d->get("IDC_PORT_TEXTURE_DETAIL")->items[0] == U"Low - quarter size" && d->get("IDC_PORT_SHADOW_DETAIL")->items[0] == U"Aus" &&
          d->get("IDC_PORT_SHADOW_DETAIL")->items[1] == U"Niedrig" && d->get("IDC_PORT_SHADOW_DETAIL")->items[2] == U"Medium" &&
          d->get("IDC_PORT_SHADOW_DETAIL")->items[3] == U"Hoch" &&d->get("IDC_PORT_MESH_DETAIL")->items[0] == U"Niedrig" &&
          d->get("IDC_PORT_WATER_DETAIL")->items[2] == U"Hoch");
    CHECK(d->get("IDC_PORT_ANISOTROPY")->selected == 3 && d->get("IDC_PORT_ANISOTROPY")->items.size() == std::size(kAnisotropyChoices) &&
          d->get("IDC_PORT_ANISOTROPY")->items[4] == U"16x" && !d->get("IDC_PORT_AMBIENT_OCCLUSION")->checked);
    CHECK(!d->get("IDC_PARTICLE_DETAIL_SLIDER")->visible);
    // [port: Gabriel] Render Scale: native by default, the listed percentages, 75 picked.
    const GuiControl* rs = d->get("IDC_PORT_RENDER_SCALE");
    CHECK(rs && rs->items.size() == std::size(kRenderScaleChoices) && rs->selected == static_cast<int32_t>(std::size(kRenderScaleChoices) - 1) &&
          rs->items.back() == U"100% (native)" && rs->items[3] == U"75%" && rs->ui_font);
    d->set_selected("IDC_PORT_PARTICLE_DETAIL", 0);
    d->set_selected("IDC_PORT_ANISOTROPY", 4);
    d->set_selected("IDC_PORT_RENDER_SCALE", 3);
    d->set_checked("IDC_PORT_AMBIENT_OCCLUSION", true);
    acts.clear();
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts.size() == 1 && acts.back().kind == MenuAction::Kind::ApplyAdvancedVideo && acts.back().advanced.particle == 0 &&
          acts.back().advanced.mesh == 55 && acts.back().advanced.anisotropy == 16 && acts.back().advanced.ambient_occlusion &&
          acts.back().advanced.bloom && acts.back().advanced.render_scale == 75);
    // t43: Apply moves Detail Level to the level the seven make (Low amid Ultra: Custom) ...
    CHECK(quality->selected == static_cast<int32_t>(kQualityCustom));
    for (const char* id : {"IDC_PORT_PARTICLE_DETAIL", "IDC_PORT_MESH_DETAIL", "IDC_PORT_TEXTURE_DETAIL", "IDC_PORT_WATER_DETAIL", "IDC_PORT_SHADER_DETAIL",
                           "IDC_PORT_SHADOW_DETAIL", "IDC_PORT_ENVIRONMENT_DETAIL"})
        d->set_selected(id, 0);
    d->set_selected("IDC_PORT_SHADOW_DETAIL", 1);  // shadows on at Low amid the Low preset's rows: Custom
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(quality->selected == static_cast<int32_t>(kQualityCustom) && acts.back().advanced.shader == kLevels4[0].value &&
          acts.back().advanced.texture == kTextureChoices[0].value && acts.back().advanced.shadow == kShadowChoices[1].value);
    d->set_selected("IDC_PORT_SHADOW_DETAIL", 0);  // everything on its first row: the Low preset
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(quality->selected == 0);
    // ... picking a level sets the seven to its preset at once, a change in one of them moves Detail Level, Custom changes nothing.
    changed("IDC_PORT_DETAIL_LEVEL", 1);
    for (const auto& e : std::initializer_list<std::pair<const char*, int32_t>>{{"IDC_PORT_PARTICLE_DETAIL", 1}, {"IDC_PORT_MESH_DETAIL", 1}, {"IDC_PORT_TEXTURE_DETAIL", 1},
                                                                                  {"IDC_PORT_WATER_DETAIL", 1}, {"IDC_PORT_SHADER_DETAIL", 1}, {"IDC_PORT_SHADOW_DETAIL", 1}})
        CHECK(d->get(e.first)->selected == e.second);
    changed("IDC_PORT_MESH_DETAIL", 3);
    CHECK(quality->selected == static_cast<int32_t>(kQualityCustom));
    changed("IDC_PORT_MESH_DETAIL", 1);
    CHECK(quality->selected == 1);
    changed("IDC_PORT_DETAIL_LEVEL", static_cast<int32_t>(kQualityCustom));
    CHECK(d->get("IDC_PORT_PARTICLE_DETAIL")->selected == 1 && d->get("IDC_PORT_MESH_DETAIL")->selected == 1);
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_OK");
    CHECK(acts.back().advanced.particle == kLevels4[1].value && acts.back().advanced.water == kLevels3[1].value &&
          acts.back().advanced.mesh == kLevels4[1].value && fe.top() == "IDD_MAIN_OPTIONS_DIALOG");
    // A stored custom scale has its own row. Applying that row or no selection keeps the stored values.
    cur.render_scale = 83;
    // The shipped Auto Detect button is hidden on the Graphics page (removed 2026-11-13).
    click("IDD_MAIN_OPTIONS_DIALOG", "IDC_PORT_MAIN_OPTIONS_GRAPHICS");
    d = fe.top() == "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG" ? env.gui.top() : nullptr;
    CHECK(d != nullptr);
    if (!d) return;
    CHECK(d->get("IDC_AUTO_DETECT") != nullptr && !d->get("IDC_AUTO_DETECT")->visible);
    rs = d->get("IDC_PORT_RENDER_SCALE");
    CHECK(rs && rs->selected == static_cast<int32_t>(std::size(kRenderScaleChoices)) && !rs->items.empty() && rs->items.back() == U"83%");
    acts.clear();
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts.size() == 1 && acts.back().advanced.render_scale == 83);
    d->set_selected("IDC_PORT_ANISOTROPY", -1);
    d->set_selected("IDC_PORT_RENDER_SCALE", -1);
    acts.clear();
    click("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_APPLY");
    CHECK(acts.size() == 1 && acts.back().advanced.anisotropy == 8 && acts.back().advanced.render_scale == 83);

    // A dialog without the port controls leaves both settings alone.
    Env plain;
    FrontEnd plain_front;
    plain_front.init(plain.gui, {}, p);
    CHECK(plain.gui.open("IDD_ADVANCED_VIDEO_OPTIONS_DIALOG"));
    acts.clear();
    plain_front.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDC_OK")}, InputFrame{}, acts);
    CHECK(acts.size() == 1 && acts.back().advanced.anisotropy == 8 && acts.back().advanced.render_scale == 83);

    constexpr AdvancedVideoSettings all100;
    CHECK(advanced_detail_level(all100) == 100 && quality_level(all100) == 3);
    // The levels are consistent: each preset reads back as itself, a mix is Custom, and the anti-aliasing ranges are where they say.
    for (size_t i = 0; i < kQualityCount; ++i) {
        AdvancedVideoSettings a;
        set_advanced_detail(a, kQualityPresets[i]);
        CHECK(quality_level(a) == i);
    }
    AdvancedVideoSettings mix;
    mix.water = 0;
    CHECK(quality_level(mix) == kQualityCustom);
    for (size_t i = 0; i < std::size(kAntiAliasChoices); ++i) CHECK(level_index(kAntiAliasChoices, kAntiAliasChoices[i].value) == i);
    CHECK(kAntiAliasChoices[0].value == kAaOff && kAntiAliasChoices[1].value == kAaSmaa && kAntiAliasChoices[2].value == kAaTaa &&
          kAntiAliasChoices[5].value == kAaMsaa8);
    // [port: Gabriel 2026-11-13] FSR is not in the anti-aliasing list: it has the Upscaler / Upscaler Quality lists.
    CHECK(std::size(kAntiAliasChoices) == 6);
    for (size_t i = 0; i < std::size(kUpscaleQualityChoices); ++i) CHECK(level_index(kUpscaleQualityChoices, kUpscaleQualityChoices[i].value) == i);
    for (size_t i = 0; i < std::size(kUpscalerChoices); ++i)
        CHECK(level_index(kUpscalerChoices, kUpscalerChoices[i].value) == i);
}

}  // namespace test_gui_screens_t
