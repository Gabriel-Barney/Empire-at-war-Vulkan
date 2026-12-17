#pragma once
#include <initializer_list>

#include "alamo/ui/gui_menus.hpp"

namespace alamo::ui::menu_detail {

inline constexpr const char* kMain = "IDD_MAIN_MENU_DIALOG";
inline constexpr const char* kSingle = "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG";
inline constexpr const char* kCampaignSelect = "IDD_CAMPAIGN_SELECTION_DIALOG";
// #452 (docs/re/SINGLE_PLAYER_DIALOGS.md "IDD_MAIN_CAMPAIGN_DIALOG" [H]): FoC's New Campaign dialog and the campaign its
// Start looks up (0xc5250).
inline constexpr const char* kMainCampaign = "IDD_MAIN_CAMPAIGN_DIALOG";
// [name-ok-begin: retail hard-code, docs/re/SINGLE_PLAYER_DIALOGS.md 0xc5250 [H] (the campaign IDC_MAIN_CAMPAIGN_START starts)]
inline constexpr const char* kMainCampaignName = "Full_Story_Campaign_Underworld";
// [name-ok-end]
inline constexpr const char* kCustomDifficulty[] = {"IDC_RADIO_CUSTOM_EASY", "IDC_RADIO_CUSTOM_MEDIUM", "IDC_RADIO_CUSTOM_HARD"};
inline constexpr const char* kCustomStaging = "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG";
inline constexpr const char* kAdvanced = "IDD_CAMPAIGN_ADVANCED_OPTIONS_DIALOG";
inline constexpr const char* kSkirmishAdvanced = "IDD_INTERNET_STAGING_DIALOG_ADVANCED_SKIRMISH_OPTIONS";  // skm1 t02 (0xea8d0)
inline constexpr const char* kSkirmish = "IDD_SKIRMISH_STAGING_DIALOG";
inline constexpr const char* kTutorial = "IDD_SELECT_TUTORIAL_DIALOG";
inline constexpr const char* kOptions = "IDD_MAIN_OPTIONS_DIALOG";
inline constexpr const char* kInGameOptions = "IDD_IN_GAME_OPTIONS_DIALOG";
inline constexpr const char* kAudio = "IDD_AUDIO_OPTIONS_DIALOG";
inline constexpr const char* kVideo = "IDD_VIDEO_OPTIONS_DIALOG";
inline constexpr const char* kAdvancedVideo = "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG";
inline constexpr const char* kGameplay = "IDD_GAMEPLAY_OPTIONS_DIALOG";
inline constexpr const char* kPause = "IDD_GAME_OPTIONS_DIALOG";
inline constexpr const char* kSave = "IDD_SAVE_GAME_DIALOG";
inline constexpr const char* kLoad = "IDD_LOAD_GAME_DIALOG";
inline constexpr const char* kQuit = "IDD_DIALOG_BOX_QUIT_CONFIRM";
inline constexpr const char* kResConfirm = "IDD_DIALOG_BOX2_CENTERED";  // t12: wide two-button box with three centred text lines
// #1036: TEXT_SUGGEST_TUTORIAL is asked in retail's wide two-button box (retail capture: 620 units, Yes left, No right, the
// caption wrapped across it); data without it asks in kQuit.
inline constexpr const char* kSuggestBox = "IDD_DIALOG_BOX2";
inline constexpr int32_t kCreditStep = 1000;  // [port]

inline MenuAction act(MenuAction::Kind k) {
    MenuAction a;
    a.kind = k;
    return a;
}
// QA D8 [port]: the combos the port adds hold plain ASCII choices, so they read in the dialog's caption font. The shipped
// combos keep the skin's Combo_Box font (GUIDialogs.xml: Arial Unicode MS, for translated text).
inline void use_ui_font(GuiDialog& d, std::initializer_list<const char*> ids) {
    for (const char* id : ids)
        if (GuiControl* c = d.get(id)) c->ui_font = true;
}

}  // namespace alamo::ui::menu_detail
