// alamo_ui_gui_tests (P4, CPU): GUIDialogs.rc / Resource.h / GUIDialogs.xml parsing, dialog placement (dialog unit ->
// canvas), controls (buttons, check / radio groups, sliders, lists, combos, edits), focus and keyboard navigation,
// modal routing through InputRouter, the menu flow (main menu -> single player -> campaign selection, pause menu ->
// save / quit, audio options, keyboard capture), load screens (Begin hidden -> shown + focused + GUI_Text_Hint_SFX,
// multiplayer rows hidden), the galactic HUD (labels, zoom alpha, build pads -> Production, queue cancel, fleet pads,
// objectives) and the Lua GUI ops. With ALAMO_FOC_DATA: the shipped files through the VFS and the real campaign list.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <vector>

#include "alamo/data/game_database.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "alamo/ui/tactical_hud.hpp"
#include "alamo/ui/hud_buttons.hpp"
#include "alamo/ui/gui_dialog.hpp"
#include "alamo/ui/gui_menus.hpp"
#include "alamo/ui/gui_resource.hpp"
#include "alamo/ui/gui_script.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/ui/load_screen.hpp"
#include "alamo/ui/picking.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#ifdef ALAMO_UI_HAVE_VFS
#include "alamo/vfs/vfs.hpp"
#endif
#ifdef ALAMO_UI_HAVE_LUA
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/ui/gui_script_lua.hpp"
#endif

using namespace alamo;
using namespace alamo::ui;

using ::alamo::test::g_fail;

namespace {

// A trimmed resource script in the shipped format (same ids / captions / rectangles as the vanilla dialogs it names,
// plus a test dialog), with the APSTUDIO blocks the parser must skip.
const char* kRc = R"RC(// Microsoft Visual C++ generated resource script.
//
#include "resource.h"
#define APSTUDIO_READONLY_SYMBOLS
#include "afxres.h"
#if !defined(AFX_RESOURCE_DLL) || defined(AFX_TARG_ENU)
LANGUAGE LANG_ENGLISH, SUBLANG_ENGLISH_US
#pragma code_page(1252)
#endif //_WIN32

IDD_MAIN_MENU_DIALOG DIALOGEX 0, 0, 512, 1024
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION |
    WS_SYSMENU
CAPTION "Dialog"
FONT 8, "Arial Black", 700, 0, 0x0
BEGIN
    PUSHBUTTON      "",IDC_MENU_CREDITS,295,381,160,160
    PUSHBUTTON      "TEXT_BUTTON_SINGLE_PLAYER_GAMES",
                    IDC_MAIN_MENU_SINGLE_PLAYER_GAMES,265,562,236,22
    PUSHBUTTON      "TEXT_BUTTON_MULTIPLAYER",IDC_MAIN_MENU_MULTIPLAYER,265,
                    598,236,23
    PUSHBUTTON      "TEXT_BUTTON_LOAD_GAME",IDC_LOAD_GAME_MAIN,265,634,236,
                    21
    PUSHBUTTON      "TEXT_BUTTON_EXIT_GAME",IDC_MAIN_MENU_EXIT2,265,706,236,
                    22
    PUSHBUTTON      "TEXT_BUTTON_OPTIONS",IDC_OPTIONS,265,670,236,22
    CTEXT           "TEXT_MAIN_MENU",IDC_STATIC_OPTIONS,257,486,254,16
    PUSHBUTTON      "TEXT_BUTTON_TUTORIAL",IDC_MAIN_MENU_TUTORIAL,265,526,
                    236,22
    PUSHBUTTON      "TEXT_BUTTON_PLAY_DEMO",IDC_MAIN_MENU_PLAY_DEMO,265,562,
                    236,22
    PUSHBUTTON      "",IDC_MENU_PETRO_LOGO,-374,642,118,118
END

IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG DIALOGEX 0, 0, 512, 1024
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "Arial Black", 700, 0, 0x0
BEGIN
    PUSHBUTTON      "TEXT_BUTTON_NEW_CAMPAIGN",IDC_NEW_CAMPAIGN_BUTTON,265,526,236,22
    PUSHBUTTON      "TEXT_BUTTON_CUSTOM_CAMPAIGN",IDC_CUSTOM_CAMPAIGN_BUTTON,265,562,236,23
    PUSHBUTTON      "TEXT_BUTTON_BACK",IDC_BACK_BUTTON_MAIN,265,634,237,22
    PUSHBUTTON      "TEXT_BUTTON_SKIRMISH",IDC_SKIRMISH_GAMES_BUTTON,265,598,236,23
    PUSHBUTTON      "TEXT_BUTTON_DEBUG_LOAD_SKIRMISH_MAP",
                    IDC_DEBUG_LOAD_SKIRMISH_MAP_BUTTON,284,723,196,22
    LISTBOX         IDC_HINT_LIST,284,658,228,107,LBS_SORT | LBS_NOINTEGRALHEIGHT | WS_TABSTOP
END

IDD_CAMPAIGN_SELECTION_DIALOG DIALOGEX 0, 0, 620, 441
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    PUSHBUTTON      "TEXT_BUTTON_CANCEL",IDC_CANCEL_BUTTON,19,398,190,24
    PUSHBUTTON      "TEXT_BUTTON_PLAY_FACTION_B",IDC_PLAY_FACTION_B_BUTTON,405,207,190,24
    LISTBOX         IDC_CAMPAIGNS_LIST,18,68,380,327,LBS_SORT |
                    LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    LTEXT           "TEXT_SELECT_CAMPAIGN_TITLE",IDC_STATIC,20,42,566,18
    PUSHBUTTON      "TEXT_BUTTON_PLAY_FACTION_A",IDC_PLAY_FACTION_A_BUTTON,405,173,190,24
    CONTROL         "",IDC_CAMPAIGN_DIFFICULTY_SLIDER,"msctls_trackbar32",
                    TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,407,111,187,17
    LTEXT           "",IDC_STATIC_DIFFICULTY_DESCRIPTION,408,89,200,16
    LTEXT           "TEXT_CAMPAIGN_DIFFICULTY",IDC_STATIC_DIFFICULTY_NAME,506,68,99,18
END

IDD_GAME_OPTIONS_DIALOG DIALOGEX 0, 0, 321, 328
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "Arial Black", 700, 0, 0x0
BEGIN
    PUSHBUTTON      "TEXT_BUTTON_LOAD_GAME",IDC_LOAD_GAME,41,103,239,24
    PUSHBUTTON      "TEXT_BUTTON_QUIT_GAME",IDC_GAME_OPTIONS_QUIT,41,232,239,24
    PUSHBUTTON      "TEXT_BUTTON_SAVE_GAME",IDC_SAVE_GAME,41,60,239,24
    LTEXT           "TEXT_GAME_OPTIONS_TITLE",IDC_STATIC_MEDIUM,20,11,289,26
    PUSHBUTTON      "TEXT_BUTTON_RESUME_GAME",IDC_GAME_OPTIONS_RESUME,41,275,239,24
    PUSHBUTTON      "TEXT_BUTTON_OPTIONS",IDC_INGAME_OPTIONS,41,146,239,24
END

IDD_SAVE_GAME_DIALOG DIALOGEX 0, 0, 640, 520
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    PUSHBUTTON      "TEXT_BUTTON_CANCEL",IDC_SAVE_CANCEL_BUTTON,17,477,176,24
    PUSHBUTTON      "TEXT_BUTTON_SAVE",IDC_SAVE_GAME_BUTTON,416,477,176,24
    EDITTEXT        IDC_SAVE_GAME_NAME_EDIT,115,443,388,18,ES_AUTOHSCROLL
    LISTBOX         IDC_SAVE_GAME_LIST,16,68,618,372,LBS_SORT |
                    LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    PUSHBUTTON      "TEXT_BUTTON_DELETE",IDC_DELETE_GAME_BUTTON,217,477,176,24
END

IDD_DIALOG_BOX_QUIT_CONFIRM DIALOGEX 0, 0, 337, 144
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    CTEXT           "TEXT_CAPTION",IDC_CAPTION,22,20,286,15
    PUSHBUTTON      "TEXT_BUTTON",IDC_DIALOG_BOX_BUTTON_LEFT,22,95,128,24
    PUSHBUTTON      "TEXT_BUTTON",IDC_DIALOG_BOX_BUTTON_RIGHT,181,95,128,24
    LTEXT           "USER STRING 1 HERE",IDC_USER_TEXT_STRING_1,17,45,296,8
    LTEXT           "USER STRING 2 HERE",IDC_USER_TEXT_STRING_2,17,63,296,8
    LTEXT           "USER STRING 3 HERE",IDC_USER_TEXT_STRING_3,17,81,296,8
END

IDD_AUDIO_OPTIONS_DIALOG DIALOGEX 0, 0, 551, 372
STYLE DS_SETFONT | DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 6, "Arial Black", 700, 0, 0x0
BEGIN
    DEFPUSHBUTTON   "TEXT_BUTTON_ACCEPT",IDC_OK,388,330,140,24
    PUSHBUTTON      "TEXT_BUTTON_CANCEL",IDC_CANCEL,14,330,140,24
    CONTROL         "",IDC_SLIDER_MASTER_VOLUME,"msctls_trackbar32",TBS_BOTH |
                    TBS_NOTICKS,287,125,242,15
    CONTROL         "",IDC_SLIDER_MUSIC_VOLUME,"msctls_trackbar32",TBS_BOTH |
                    TBS_NOTICKS,287,236,242,15
    CONTROL         "",IDC_SLIDER_SOUND_EFFECTS_VOLUME,"msctls_trackbar32",TBS_BOTH |
                    TBS_NOTICKS,287,162,242,15
    CONTROL         "",IDC_SLIDER_DIALOG_VOLUME,"msctls_trackbar32",TBS_BOTH |
                    TBS_NOTICKS,287,199,242,15
END

IDD_KEYBOARD_OPTIONS_DIALOG DIALOGEX 0, 0, 880, 542
STYLE DS_SETFONT | DS_MODALFRAME | DS_FIXEDSYS | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "MS Shell Dlg", 400, 0, 0x1
BEGIN
    DEFPUSHBUTTON   "TEXT_BUTTON_BACK",IDC_OK,15,502,173,26
    PUSHBUTTON      "TEXT_BUTTON_ACCEPT",IDC_APPLY,685,502,173,26
    EDITTEXT        IDC_EDIT_STOP,303,360,108,15,ES_CENTER | ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_GROUP_1_SELECT,303,60,108,15,ES_CENTER | ES_AUTOHSCROLL
END

IDD_SKIRMISH_BATTLE_LOAD_DIALOG DIALOGEX 0, 0, 975, 718
STYLE DS_SETFONT | DS_MODALFRAME | DS_FIXEDSYS | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "MS Shell Dlg", 400, 0, 0x1
BEGIN
    DEFPUSHBUTTON   "TEXT_BUTTON_BEGIN",IDC_BEGIN_BUTTON,575,665,168,33
    LISTBOX         IDC_LIST_REFERENCE,51,184,391,452,LBS_SORT |
                    LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    LTEXT           "current planet name",IDC_STATIC_PLANET_NAME,91,80,623,18
    CONTROL         "",IDC_PLANET_ICON,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,
                    464,166,435,435
    CONTROL         "",IDC_MAP_ICON,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,610,200,300,300
    CONTROL         "",IDC_PROGRESS_SOLO,"msctls_progress32",WS_BORDER,452,
                    617,465,21
    CONTROL         "",IDC_PROGRESS0,"msctls_progress32",WS_BORDER,661,597,224,14
    CONTROL         "",IDC_PROGRESS1,"msctls_progress32",WS_BORDER,661,580,224,14
    RTEXT           "Name 0",IDC_PLAYER_NAME_0,401,595,247,18
    RTEXT           "Name 1",IDC_PLAYER_NAME_1,401,578,247,18
    LTEXT           "TEXT_SAVELOAD_LOADING_MSG",IDC_STATIC_LOADING,457,616,445,14
END

IDD_SPACE_MISSION_LOAD_DIALOG DIALOGEX 0, 0, 975, 718
STYLE DS_SETFONT | DS_MODALFRAME | DS_FIXEDSYS | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "MS Shell Dlg", 400, 0, 0x1
BEGIN
    LTEXT           "current planet name",IDC_STATIC_PLANET_NAME,60,75,866,18
    LTEXT           "Mission",IDC_MISSION_STATIC,60,170,350,275
    LISTBOX         IDC_MISSION_LIST,50,190,400,275,LBS_SORT | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    CONTROL         "",IDC_MAP_ICON,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,540,235,300,300
    CONTROL         "",IDC_PROGRESS_SOLO,"msctls_progress32",WS_BORDER,452,613,465,21
END

IDD_TEST_WIDGETS DIALOGEX 0, 0, 400, 300
STYLE DS_SETFONT | WS_POPUP
CAPTION "Widgets"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    COMBOBOX        IDC_W_COMBO,10,10,150,70,CBS_DROPDOWNLIST | WS_TABSTOP
    LISTBOX         IDC_W_LIST,10,100,200,100,WS_VSCROLL | WS_TABSTOP
    EDITTEXT        IDC_W_EDIT,220,10,60,16,ES_AUTOHSCROLL
    EDITTEXT        IDC_W_EDIT_FIXED,220,40,60,16
    CONTROL         "",IDC_RADIO_CUSTOM_MEDIUM,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,252,100,25,25
    CONTROL         "",IDC_RADIO_CUSTOM_HARD,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,220,100,25,25
    CONTROL         "",IDC_RADIO_CUSTOM_EASY,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,220,135,175,23
    LTEXT           "",IDC_CAMPAIGN_DESCRIPTION,10,210,200,30
    LTEXT           "",IDC_DIFFICULT_HEADER,10,250,200,20
END

IDD_TEST_CONTROLS DIALOGEX 0, 0, 400, 300
STYLE DS_SETFONT | WS_POPUP
CAPTION "Quote ""test"""
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    DEFPUSHBUTTON   "OK",IDC_TEST_OK,10,260,80,24
    PUSHBUTTON      "Hidden",IDC_TEST_HIDDEN,100,260,80,24,NOT WS_VISIBLE
    PUSHBUTTON      "Off",IDC_TEST_OFF,190,260,80,24,WS_DISABLED | NOT WS_TABSTOP
    CONTROL         "Check",IDC_TEST_CHECK,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,10,10,100,12
    CONTROL         "A",IDC_TEST_RA,"Button",BS_AUTORADIOBUTTON | WS_GROUP,10,30,80,12
    CONTROL         "B",IDC_TEST_RB,"Button",BS_AUTORADIOBUTTON,10,45,80,12
    CONTROL         "Tab",IDC_TEST_RC,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE | WS_GROUP,10,60,80,16
    CONTROL         "",IDC_TEST_SLIDER,"msctls_trackbar32",TBS_BOTH | WS_TABSTOP,120,10,200,15
    LISTBOX         IDC_TEST_LIST,120,40,200,60,LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP
    COMBOBOX        IDC_TEST_COMBO,120,110,150,80,CBS_DROPDOWN | WS_TABSTOP
    EDITTEXT        IDC_TEST_EDIT,120,200,150,16,ES_AUTOHSCROLL
    LTEXT           "Label",IDC_STATIC,10,90,100,12
    RTEXT           "Right",IDC_STATIC,10,105,100,12
    CONTROL         "",IDC_TEST_PROGRESS,"msctls_progress32",WS_BORDER,10,130,100,10
    CONTROL         "Custom2",IDC_TEST_IMAGE,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,330,10,60,60
    GROUPBOX        "Static",IDC_STATIC,5,5,115,85
END

IDD_TEST_WORDS DIALOGEX 0, 0, 400, 300
STYLE DS_SETFONT | WS_POPUP
CAPTION "Words"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    CTEXT           "Barracks Hangar",IDC_TEST_WORDS,10,10,40,120
END

#ifdef APSTUDIO_INVOKED
GUIDELINES DESIGNINFO
BEGIN
    IDD_MAIN_MENU_DIALOG, DIALOG
    BEGIN
        LEFTMARGIN, 7
        BOTTOMMARGIN, 528
    END
END
#endif    // APSTUDIO_INVOKED

1 TEXTINCLUDE
BEGIN
    "resource.h\0"
END
)RC";

const char* kResourceH = R"(//{{NO_DEPENDENCIES}}
#define IDD_MAIN_MENU_DIALOG            5
#define IDD_LAN_LOBBY                   103
#define IDD_LAN_LOBBY_DIALOG            103
#define IDC_MENU_PETRO_LOGO             1988
#define IDC_HEX                         0x7f0
#ifdef APSTUDIO_INVOKED
#define _APS_NEXT_RESOURCE_VALUE        217
#endif
)";

const char* kSkinXml = R"(<?xml version="1.0" encoding="utf-8"?>
<GUIDialogs>
  <Textures File="MT_CommandBar" Compressed_File="MT_CommandBarCompressed">
    <Default>
      <Frame_Top_Left>i_dialogue_00.tga</Frame_Top_Left>
      <Frame_Background>i_dialogue_frame_middle_thick.tga</Frame_Background>
      <Button_Left>i_dialogue_button_large_left.tga</Button_Left>
      <Button_Middle>i_dialogue_button_large_middle.tga</Button_Middle>
      <Button_Right>i_dialogue_button_large_right.tga</Button_Right>
      <Button_Middle_Mouse_Over>i_dialogue_button_large_middle_mouse_over.tga</Button_Middle_Mouse_Over>
      <Check_On>i_dialogue_check_on.tga</Check_On>
      <Radio_On>compact.tga</Radio_On>
      <Progress_Bar_Left>bar_left.tga</Progress_Bar_Left>
      <Progress_Bar_Right>bar_right.tga</Progress_Bar_Right>
      <Progress_Bar_Middle_Off>bar_empty.tga</Progress_Bar_Middle_Off>
      <Progress_Bar_Middle_On>bar_full.tga</Progress_Bar_Middle_On>
    </Default>
    <!-- override -->
    <IDC_MENU_PETRO_LOGO><Button_Middle>i_button_petro.tga</Button_Middle></IDC_MENU_PETRO_LOGO>
    <IDC_RADIO_CUSTOM_MEDIUM><Radio_On>wide.tga</Radio_On><Radio_Off>off.tga</Radio_Off></IDC_RADIO_CUSTOM_MEDIUM>
    <IDC_RADIO_CUSTOM_HARD><Radio_On>wide.tga</Radio_On></IDC_RADIO_CUSTOM_HARD>
    <IDC_RADIO_CUSTOM_EASY><Radio_On>wide.tga</Radio_On></IDC_RADIO_CUSTOM_EASY>
    <IDD_MAIN_MENU_DIALOG>
      <Frame_Top_Left>none</Frame_Top_Left>
      <Frame_Background>MenuBack_overlay_panel.tga</Frame_Background>
    </IDD_MAIN_MENU_DIALOG>
    <IDC_MENU_CREDITS>
      <Button_Right>i_button_credits.tga</Button_Right>
    </IDC_MENU_CREDITS>
    <IDC_MAP_ICON>
      <Small_Frame_Left>i_test_small_frame_left.tga</Small_Frame_Left>
    </IDC_MAP_ICON>
    <IDD_TEST_WIDGETS>
      <Combo_Box_Popdown_Button>i_test_combo_button.tga</Combo_Box_Popdown_Button>
      <Scroll_Up_Button>i_test_scroll_up.tga</Scroll_Up_Button>
      <Scroll_Down_Button>i_test_scroll_down.tga</Scroll_Down_Button>
      <Scroll_Down_Button_Mouse_Over>i_test_scroll_down_mouse_over.tga</Scroll_Down_Button_Mouse_Over>
      <Scroll_Down_Button_Pressed>i_test_scroll_down_pressed.tga</Scroll_Down_Button_Pressed>
    </IDD_TEST_WIDGETS>
  </Textures>
  <Fonts>
    <Default>
      <Global_Default><Name>EmpireAtWar-Medium</Name><Size>7</Size><Top_Color>195,171,2,255</Top_Color>
        <Bottom_Color>195,171,2,255</Bottom_Color><Emboss>No</Emboss><Outline>No</Outline></Global_Default>
      <Push_Button><Name>EmpireAtWar-Bold</Name><Character_Padding>0</Character_Padding><Stretch_Factor>1</Stretch_Factor>
        <Size>8</Size><Bottom_Color>253,248,212,255</Bottom_Color><Top_Color>253,248,212,255</Top_Color><Emboss>Yes</Emboss>
        <Outline>No</Outline></Push_Button>
      <L_Text><Name>EmpireAtWar-Medium</Name><Size>7</Size><Stretch_Factor>1.3</Stretch_Factor>
        <Top_Color>253,248,212,255</Top_Color><Bottom_Color>200,100,50,255</Bottom_Color></L_Text>
    </Default>
    <IDC_HINT_LIST><Name>Arial Unicode MS</Name><Size>7</Size><Top_Color>255,255,255,255</Top_Color>
      <Bottom_Color>255,255,255,255</Bottom_Color><Emboss>No</Emboss><Outline>No</Outline></IDC_HINT_LIST>
    <IDD_SKIRMISH_BATTLE_LOAD_DIALOG><L_Text><Name>EmpireAtWar-Medium</Name><Size>8</Size>
      <Top_Color>195,171,2,255</Top_Color><Bottom_Color>195,171,2,255</Bottom_Color></L_Text></IDD_SKIRMISH_BATTLE_LOAD_DIALOG>
  </Fonts>
  <Tooltips><IDC_TEST_CHECK><TextID>TEXT_TIP</TextID></IDC_TEST_CHECK></Tooltips>
</GUIDialogs>
)";

TextureAtlas gui_atlas() {
    TextureAtlas a;
    a.texture_width = a.texture_height = 256;
    a.add({"i_dialogue_00.tga", 0, 0, 16, 16, true});
    a.add({"i_dialogue_frame_middle_thick.tga", 16, 0, 16, 16, true});
    a.add({"i_dialogue_button_large_left.tga", 32, 0, 8, 32, true});
    a.add({"i_dialogue_button_large_middle.tga", 40, 0, 8, 32, true});
    a.add({"i_dialogue_button_large_right.tga", 48, 0, 8, 32, true});
    a.add({"i_dialogue_button_large_middle_mouse_over.tga", 56, 0, 8, 32, true});
    a.add({"i_dialogue_check_on.tga", 64, 0, 12, 12, true});
    a.add({"i_test_combo_button.tga", 80, 0, 22, 25, true});
    a.add({"i_test_scroll_up.tga", 104, 0, 16, 16, true});
    a.add({"i_test_scroll_down.tga", 120, 0, 16, 16, true});
    a.add({"i_test_scroll_down_mouse_over.tga", 136, 0, 16, 16, true});
    a.add({"i_test_scroll_down_pressed.tga", 152, 0, 16, 16, true});
    a.add({"i_test_small_frame_left.tga", 168, 0, 2, 18, true});
    a.add({"compact.tga", 176, 0, 16, 16, true});
    a.add({"wide.tga", 70, 64, 175, 23, true});
    a.add({"off.tga", 77, 90, 175, 23, true});
    a.add({"bar_left.tga", 0, 96, 2, 15, true});
    a.add({"bar_right.tga", 2, 96, 2, 15, true});
    a.add({"bar_empty.tga", 4, 96, 17, 15, true});
    a.add({"bar_full.tga", 21, 96, 17, 15, true});
    return a;
}

struct Env {
    DialogScript script;
    ResourceIds ids;
    GuiSkin skin;
    TextureAtlas atlas = gui_atlas();
    TextDatabase text;
    std::unique_ptr<GlyphRasterizer> raster = make_box_rasterizer();
    FontCache fonts{*raster};
    GuiManager gui;
    InputRouter router;
    std::vector<std::string> sfx;
    double now = 10.0;
    uint8_t down = 0;
    Env() {
        std::string err;
        script.parse(kRc, &err);
        ids.parse(kResourceH);
        const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kSkinXml), "GUIDialogs.xml");
        skin.parse(doc.root());
        text.add("TEXT_BUTTON_BEGIN", u"Begin");
        text.add("TEXT_DIFFICULTY_NORMAL_NAME", u"Normal");
        text.add("TEXT_BUTTON_YES", u"Yes");
        text.add("Hint_IDC_SKIRMISH_GAMES_BUTTON", u"Fight a single battle.");
        gui.init(script, skin, atlas, fonts, &text);
        gui.resize(1024, 768);
        gui.set_sfx_hook([this](std::string_view e, int32_t) { sfx.emplace_back(e); });
    }
    Vec2f px_of(const GuiDialog& d, std::string_view id) const {
        const GuiRect r = d.control_rect(static_cast<size_t>(d.find(id)));
        return gui.canvas().canvas_to_pixel(0.5f * (r.min.x + r.max.x), 0.5f * (r.min.y + r.max.y) - 2.0f);
    }
    // One frame: mouse at (x, y), left button `left` (held after the frame), keys pressed this frame.
    std::vector<GuiEvent> frame(Vec2f px, bool left, std::initializer_list<uint16_t> keys = {}, bool shift = false,
                                std::u32string_view typed = {}, RoutedInput* out = nullptr) {
        InputFrame f;
        f.time = now;
        f.width = 1024;
        f.height = 768;
        f.mouse_x = static_cast<int32_t>(px.x);
        f.mouse_y = static_cast<int32_t>(px.y);
        const uint8_t lb = button_bit(Button::Left);
        f.buttons_down = left ? lb : 0;
        f.buttons_pressed = (left && !(down & lb)) ? lb : 0;
        f.buttons_released = (!left && (down & lb)) ? lb : 0;
        down = f.buttons_down;
        for (uint16_t k : keys) {
            f.keys_pressed.set(k);
            f.keys_down.set(k);
        }
        if (shift) f.keys_down.set(vk::kShift);
        if (ctrl) f.keys_down.set(vk::kControl);
        f.wheel = wheel;
        wheel = 0.0f;
        RouteHooks hooks;
        gui.install(hooks);
        RoutedInput ri;
        router.route(f, hooks, ri);
        std::vector<GuiEvent> ev;
        gui.update(f, ri, now, ev, typed);
        if (out) *out = ri;
        now += 0.05;
        last = f;
        return ev;
    }
    std::vector<GuiEvent> click(const GuiDialog& d, std::string_view id) {
        const Vec2f p = px_of(d, id);
        std::vector<GuiEvent> ev = frame(p, false);
        std::vector<GuiEvent> a = frame(p, true);
        std::vector<GuiEvent> b = frame(p, false);
        ev.insert(ev.end(), a.begin(), a.end());
        ev.insert(ev.end(), b.begin(), b.end());
        return ev;
    }
    InputFrame last;
    bool ctrl = false;    // Ctrl held in the next frames
    float wheel = 0.0f;   // wheel notches of the next frame
    Vec2f at(Vec2f canvas) const { return gui.canvas().canvas_to_pixel(canvas.x, canvas.y); }
    static Vec2f mid(const GuiRect& r) { return {0.5f * (r.min.x + r.max.x), 0.5f * (r.min.y + r.max.y)}; }
};

bool has_event(const std::vector<GuiEvent>& ev, GuiEvent::Kind k, std::string_view control, int32_t value = -999) {
    for (const GuiEvent& e : ev)
        if (e.kind == k && (control.empty() || e.control == control) && (value == -999 || e.value == value)) return true;
    return false;
}

void test_parse() {
    Env env;
    const DialogScript& s = env.script;
    CHECK(s.dialogs().size() == 13);
    CHECK(s.warnings.empty());
    for (const std::string& w : s.warnings) std::printf("  warning: %s\n", w.c_str());
    const RcDialog* mm = s.find("IDD_MAIN_MENU_DIALOG");
    CHECK(mm && mm->w == 512 && mm->h == 1024 && mm->centered() && mm->font_size == 8 && mm->font_face == "Arial Black");
    CHECK(mm && mm->controls.size() == 10);
    if (mm) {
        const RcControl& sp = mm->controls[1];  // continuation lines
        CHECK(sp.id == "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES" && sp.caption == "TEXT_BUTTON_SINGLE_PLAYER_GAMES" && sp.x == 265 &&
              sp.y == 562 && sp.w == 236 && sp.h == 22 && sp.gadget == GuiGadgetType::PushButton && sp.tabstop);
        const RcControl& logo = mm->controls[9];
        CHECK(logo.x == -374 && logo.id == "IDC_MENU_PETRO_LOGO");
        CHECK(mm->controls[6].gadget == GuiGadgetType::Text && mm->controls[6].align == TextAlign::Center && !mm->controls[6].tabstop);
    }
    const RcDialog* t = s.find("idd_test_controls");  // case-insensitive lookup
    CHECK(t && t->caption == "Quote \"test\"");
    if (t) {
        auto c = [&](std::string_view id) { return t->controls[static_cast<size_t>(t->find(id))]; };
        CHECK(c("IDC_TEST_OK").default_button && c("IDC_TEST_OK").tabstop);
        CHECK(!c("IDC_TEST_HIDDEN").visible && c("IDC_TEST_HIDDEN").has_style("!WS_VISIBLE"));
        CHECK(c("IDC_TEST_OFF").disabled && !c("IDC_TEST_OFF").tabstop);
        CHECK(c("IDC_TEST_CHECK").gadget == GuiGadgetType::CheckBox && c("IDC_TEST_CHECK").class_name == "Button");
        CHECK(c("IDC_TEST_RA").gadget == GuiGadgetType::RadioButton && c("IDC_TEST_RA").group);
        CHECK(c("IDC_TEST_RC").pushlike);
        CHECK(c("IDC_TEST_SLIDER").gadget == GuiGadgetType::TrackbarSlider && c("IDC_TEST_SLIDER").tabstop);
        CHECK(c("IDC_TEST_LIST").gadget == GuiGadgetType::ListBox && c("IDC_TEST_COMBO").gadget == GuiGadgetType::ComboBox);
        CHECK(c("IDC_TEST_EDIT").gadget == GuiGadgetType::EditBox && c("IDC_TEST_EDIT").tabstop);
        CHECK(c("IDC_TEST_PROGRESS").gadget == GuiGadgetType::ProgressBar);
        CHECK(c("IDC_TEST_IMAGE").gadget == GuiGadgetType::CustomImage && !c("IDC_TEST_IMAGE").tabstop);
        CHECK(t->controls.back().gadget == GuiGadgetType::Frame);
    }
    CHECK(env.ids.size() == 6 && env.ids.id("IDC_HEX") == 0x7f0 && env.ids.id("IDD_LAN_LOBBY_DIALOG") == 103 &&
          env.ids.name(103) == "IDD_LAN_LOBBY" && !env.ids.id("IDC_NOPE").has_value());
    // Skin: precedence control > dialog > Default, "none" = no texture.
    const GuiSkin& k = env.skin;
    CHECK(k.atlas_file == "MT_CommandBar" && k.compressed_atlas_file == "MT_CommandBarCompressed");
    CHECK(k.texture("IDD_SAVE_GAME_DIALOG", "", "Frame_Top_Left") == "i_dialogue_00.tga");
    CHECK(k.texture("IDD_MAIN_MENU_DIALOG", "", "Frame_Top_Left").empty());
    CHECK(k.texture("IDD_MAIN_MENU_DIALOG", "IDC_X", "frame_background") == "MenuBack_overlay_panel.tga");
    CHECK(k.texture("IDD_MAIN_MENU_DIALOG", "IDC_MENU_CREDITS", "Button_Right") == "i_button_credits.tga");
    CHECK(k.texture("IDD_MAIN_MENU_DIALOG", "IDC_MENU_CREDITS", "Button_Left") == "i_dialogue_button_large_left.tga");
    CHECK(k.texture("", "", "Unknown_Key").empty());
    const GuiFontSpec& pb = k.font("IDD_X", "IDC_Y", GuiGadgetType::PushButton, TextAlign::Center);
    CHECK(pb.face == "EmpireAtWar-Bold" && pb.size == 8.0f && pb.emboss && (pb.top == Rgba8{253, 248, 212, 255}));
    const GuiFontSpec& lt = k.font("IDD_X", "IDC_Y", GuiGadgetType::Text, TextAlign::Left);
    CHECK(lt.stretch == 1.3f && (lt.bottom == Rgba8{200, 100, 50, 255}) && !lt.emboss);
    CHECK(k.font("IDD_SKIRMISH_BATTLE_LOAD_DIALOG", "IDC_STATIC", GuiGadgetType::Text, TextAlign::Left).size == 8.0f);
    CHECK(k.font("IDD_X", "IDC_HINT_LIST", GuiGadgetType::ListBox, TextAlign::Left).face == "Arial Unicode MS");
    CHECK(k.font("IDD_X", "", GuiGadgetType::Text, TextAlign::Center).face == "EmpireAtWar-Medium");  // C_Text -> global
    CHECK(k.tooltip("idc_test_check") == "TEXT_TIP" && k.tooltip_count() == 1);
    // modc t34 (legacy docs/re/UI.md 3.2): a run of commas is one separator, as spaces and tabs ("215,,22": height 22, no empty field).
    {
        DialogScript dc;
        std::string err;
        dc.parse("IDD_DC DIALOGEX 0, 0, 512, 1024\nBEGIN\n    PUSHBUTTON      \"TEXT_A\",\n                    IDC_A,265,550,215,,22\n"
                 "    PUSHBUTTON      \"TEXT_B\",IDC_B,265,,590 ,\t215,23\nEND\n",
                 &err);
        const RcDialog* d = dc.find("IDD_DC");
        CHECK(d && d->controls.size() == 2);
        if (d && d->controls.size() == 2) {
            const RcControl& a = d->controls[0];
            const RcControl& b = d->controls[1];
            CHECK(a.id == "IDC_A" && a.x == 265 && a.y == 550 && a.w == 215 && a.h == 22 && a.visible);
            CHECK(b.id == "IDC_B" && b.x == 265 && b.y == 590 && b.w == 215 && b.h == 23);
        }
    }
}

void test_placement() {
    Env env;
    GuiDialog* mm = env.gui.open("IDD_MAIN_MENU_DIALOG");
    CHECK(mm != nullptr);
    if (!mm) return;
    env.gui.set_image_resolver([](std::string_view name) {
        GuiImage image;
        image.valid = name == "i_button_petro.tga";
        image.page = kHudPageImageBase;
        image.size = {118, 118};
        return image;
    });
    // Column dialog (taller than the canvas): top-right corner; 1 dialog unit = 1 canvas unit = 1 pixel at 1024 x 768.
    CHECK(mm->origin() == (Vec2f{0.0f, 384.0f}));
    const Vec2f sp = env.gui.canvas().canvas_to_pixel(mm->control_rect(static_cast<size_t>(mm->find("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"))).min.x,
                                                      mm->control_rect(static_cast<size_t>(mm->find("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"))).max.y);
    CHECK(std::fabs(sp.x - (512.0f + 265.0f)) < 0.01f && std::fabs(sp.y - 562.0f) < 0.01f);
    const GuiRect logo = mm->control_rect(static_cast<size_t>(mm->find("IDC_MENU_PETRO_LOGO")));
    CHECK(std::fabs(logo.min.x - (-374.0f)) < 0.01f);  // left of the column
    GuiDialog* qc = env.gui.open("IDD_DIALOG_BOX_QUIT_CONFIRM");
    CHECK(qc && qc->origin() == (Vec2f{-168.5f, 72.0f}));  // centred (337 x 144)
    if (!qc) return;
    // Widescreen: canvas widens to 1365.3 units, the column moves to the screen's right edge (base 20.jpg), units stay
    // 768 tall; the Petroglyph hotspot follows the stretched backdrop (GALAXY_MAP_PRESENTATION §5: 4:3 x x 1365.3 / 1024).
    env.gui.resize(1920, 1080);
    // [port: Gabriel 2026-12-08] as retail (retail-1034-video-dialog, Widescreen ticked): every dialog's x and widths stretch by
    // (canvas aspect) / (4:3), 1.333 at 16:9 - the column ends on the right edge, the confirm box stays centred.
    {
        const float k = env.gui.canvas().width / env.gui.canvas().height * 0.75f;
        CHECK(std::fabs(k - 4.0f / 3.0f) < 0.01f && std::fabs(mm->stretch_x() - k) < 1e-4f && std::fabs(qc->stretch_x() - k) < 1e-4f);
        CHECK(std::fabs(mm->origin().x - (0.5f * env.gui.canvas().width - 512.0f * k)) < 0.01f && mm->origin().y == 384.0f);
        CHECK(std::fabs(mm->rect().max.x - 0.5f * env.gui.canvas().width) < 0.01f);
        const GuiRect qr = qc->rect();
        CHECK(std::fabs(qr.width() - 337.0f * k) < 0.01f && std::fabs(qr.min.x + qr.max.x) < 1.01f && std::fabs(qr.height() - 144.0f) < 0.01f);
        // #1489 / #1491: full-screen art (load screens, battle summary) covers the whole 16:9 canvas, as retail's.
        const GuiRect ar = full_screen_art_rect(*qc);
        CHECK(std::fabs(ar.width() - env.gui.canvas().width) < 0.01f && std::fabs(ar.height() - env.gui.canvas().height) < 0.01f);
    }
    {
        HudDrawList dl;
        env.gui.build(dl, 0.0);
        const GuiRect lw = mm->control_rect(static_cast<size_t>(mm->find("IDC_MENU_PETRO_LOGO")));
        const float sx = env.gui.canvas().width / 1024.0f;
        CHECK(std::fabs(lw.min.x + 374.0f * sx) < 0.01f && std::fabs(lw.width() - 128.0f * sx) < 0.01f &&
              std::fabs(lw.height() - 128.0f) < 0.01f);
        const Vec2f lp = env.gui.canvas().canvas_to_pixel(lw.min.x, lw.max.y);
        std::printf("placement: petro hotspot left edge %.1f px at 1920 x 1080\n", lp.x);
    }
    env.gui.resize(1280, 1024);  // taller than 4:3: canvas 1024 x 819.2, top edge follows
    CHECK(mm->origin().x == 0.0f && std::fabs(mm->origin().y - 409.6f) < 0.01f);
    // Playtest 3 t13: the Petroglyph button's art lands on the logo painted into MenuBack_overlay at every aspect. Measured
    // from the shipped art (Patch2.meg): the logo's opaque pixels span x 145..262, y 668..748 of the 1024 x 768 overlay;
    // i_button_petro (118 x 118, drawn at 128 x 128) has its content at x 7..115, y 24..98. The overlay
    // is one quad over the whole canvas, so the content must map through the same stretch.
    {
        struct Size {
            uint32_t w, h;
        };
        for (const Size sz : {Size{1024, 768}, Size{1280, 720}, Size{1920, 1080}, Size{2560, 1440}, Size{3440, 1440}, Size{1280, 1024}, Size{1920, 1200}}) {
            env.gui.resize(sz.w, sz.h);
            HudDrawList dl;
            env.gui.build(dl, 0.0);
            const GuiRect r = mm->control_rect(static_cast<size_t>(mm->find("IDC_MENU_PETRO_LOGO")));
            const float qw = r.width(), qh = r.height();
            const GuiRect content{{r.min.x + qw * 7.0f / 118.0f, r.max.y - qh * 99.0f / 118.0f},  // art edges x 7 .. 116, y 24 .. 99 of 118
                                  {r.min.x + qw * 116.0f / 118.0f, r.max.y - qh * 24.0f / 118.0f}};
            const float cw = env.gui.canvas().width, ch = env.gui.canvas().height;
            const float psx = cw / 1024.0f, psy = ch / 768.0f;
            const GuiRect painted{{-0.5f * cw + 145.0f * psx, 0.5f * ch - 749.0f * psy}, {-0.5f * cw + 263.0f * psx, 0.5f * ch - 668.0f * psy}};
            const float tol = 1.6f * std::max(psx, psy);  // ~1.5 base pixels (the art is scaled by 128 / 118, not exactly 1)
            const bool ok = std::fabs(content.min.x - painted.min.x) < tol && std::fabs(content.max.x - painted.max.x) < tol &&
                            std::fabs(content.min.y - painted.min.y) < tol && std::fabs(content.max.y - painted.max.y) < tol;
            if (!ok)
                std::printf("petro logo off at %u x %u: content %.1f..%.1f x %.1f..%.1f vs painted %.1f..%.1f x %.1f..%.1f\n", sz.w, sz.h,
                            content.min.x, content.max.x, content.min.y, content.max.y, painted.min.x, painted.max.x, painted.min.y,
                            painted.max.y);
            CHECK(ok);
        }
    }
    env.gui.resize(1920, 1080);
    const float px_per_unit = 1.0f / env.gui.canvas().units_per_pixel_y;
    CHECK(std::fabs(px_per_unit - 1080.0f / 768.0f) < 1e-4f);
    // Stack order, bring-to-top, close.
    CHECK(env.gui.open_count() == 2 && env.gui.top() == qc);
    env.gui.open("IDD_MAIN_MENU_DIALOG");
    CHECK(env.gui.top() == mm && env.gui.open_names().front() == "IDD_DIALOG_BOX_QUIT_CONFIRM");
    env.gui.close("IDD_MAIN_MENU_DIALOG");
    CHECK(env.gui.open_count() == 1 && env.gui.top() == qc);
    CHECK(env.gui.open("IDD_NOPE") == nullptr);
    // Captions: text key resolved, else as written.
    GuiDialog* lo = env.gui.open("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
    CHECK(lo && lo->get("IDC_BEGIN_BUTTON")->text == U"Begin" && lo->get("IDC_PLAYER_NAME_0")->text == U"Name 0");
}

void test_routing_and_controls() {
    Env env;
    GuiDialog* d = env.gui.open("IDD_TEST_CONTROLS");
    CHECK(d != nullptr);
    if (!d) return;
    // Modal: a press anywhere goes to the dialog; the world sees nothing; keys go to the dialog.
    RoutedInput ri;
    env.frame({5, 5}, true, {}, false, {}, &ri);
    CHECK(ri.owner[0] == PointerTarget::Dialog && ri.world.buttons_pressed == 0 && !ri.keys_to_world);
    env.frame({5, 5}, false);
    // Non-modal: only presses inside it.
    env.gui.open("IDD_TEST_CONTROLS", GuiOpenOptions{false, false});
    env.frame({5, 5}, true, {}, false, {}, &ri);
    CHECK(ri.owner[0] == PointerTarget::World && ri.keys_to_world);
    env.frame({5, 5}, false);
    env.frame(env.px_of(*d, "IDC_TEST_OK"), true, {}, false, {}, &ri);
    CHECK(ri.owner[0] == PointerTarget::Dialog);
    env.frame(env.px_of(*d, "IDC_TEST_OK"), false);
    d = env.gui.open("IDD_TEST_CONTROLS");  // modal again

    // Push button: hover SFX, click on release over it, press SFX.
    env.frame({1000, 700}, false);
    env.sfx.clear();
    auto ev = env.click(*d, "IDC_TEST_OK");
    CHECK(has_event(ev, GuiEvent::Kind::Clicked, "IDC_TEST_OK"));
    CHECK(env.sfx.size() >= 2 && env.sfx.front() == "GUI_Common_Dialog_Button_Hilight" && env.sfx.back() == "GUI_Common_Dialog_Button_Press");
    // Press on a button, release elsewhere: no click. Disabled / hidden buttons never click.
    env.frame(env.px_of(*d, "IDC_TEST_OK"), true);
    ev = env.frame({1000, 700}, false);
    CHECK(!has_event(ev, GuiEvent::Kind::Clicked, ""));
    CHECK(!has_event(env.click(*d, "IDC_TEST_OFF"), GuiEvent::Kind::Clicked, ""));
    // Check box toggles; radios are exclusive inside their WS_GROUP group only.
    ev = env.click(*d, "IDC_TEST_CHECK");
    CHECK(has_event(ev, GuiEvent::Kind::Checked, "IDC_TEST_CHECK", 1) && d->get("IDC_TEST_CHECK")->checked);
    env.click(*d, "IDC_TEST_RC");
    env.click(*d, "IDC_TEST_RA");
    CHECK(d->get("IDC_TEST_RA")->checked && d->get("IDC_TEST_RC")->checked);
    ev = env.click(*d, "IDC_TEST_RB");
    CHECK(has_event(ev, GuiEvent::Kind::Checked, "IDC_TEST_RB", 1) && d->get("IDC_TEST_RB")->checked &&
          !d->get("IDC_TEST_RA")->checked && d->get("IDC_TEST_RC")->checked);
    // Slider: a track press at the right end -> 100; a thumb drag to the left edge -> 0 and the release; keys.
    {
        const GuiRect r = d->control_rect(static_cast<size_t>(d->find("IDC_TEST_SLIDER")));
        const Vec2f right = env.gui.canvas().canvas_to_pixel(r.max.x - 0.5f, 0.5f * (r.min.y + r.max.y));
        const Vec2f left = env.gui.canvas().canvas_to_pixel(r.min.x + 0.5f, 0.5f * (r.min.y + r.max.y));
        env.sfx.clear();
        env.frame(right, false);  // entering the slider is a hover, the press a Button_Press
        CHECK(env.sfx.size() == 1 && env.sfx[0] == "GUI_Common_Dialog_Button_Hilight");
        ev = env.frame(right, true);
        CHECK(has_event(ev, GuiEvent::Kind::ValueChanged, "IDC_TEST_SLIDER", 100));
        CHECK(env.sfx.size() == 2 && env.sfx[1] == "GUI_Common_Dialog_Button_Press");
        ev = env.frame(left, true);  // #576: that press was on the track (the thumb sat at the left): no drag follows
        CHECK(!has_event(ev, GuiEvent::Kind::ValueChanged, "IDC_TEST_SLIDER") && d->get("IDC_TEST_SLIDER")->value == 100);
        ev = env.frame(left, false);  // and no release
        CHECK(!has_event(ev, GuiEvent::Kind::SliderReleased, "IDC_TEST_SLIDER"));
        {  // #62 t01 / #576: a drag from the thumb ends on the mouse-up with the release (retail trackbar event 5, 0x1d6290)
            const GuiRect th = env.gui.slider_thumb(*d, static_cast<size_t>(d->find("IDC_TEST_SLIDER")));
            const Vec2f on = env.gui.canvas().canvas_to_pixel(0.5f * (th.min.x + th.max.x), 0.5f * (th.min.y + th.max.y));
            env.frame(on, true);
            env.frame(right, true);
            ev = env.frame(left, true);
            CHECK(has_event(ev, GuiEvent::Kind::ValueChanged, "IDC_TEST_SLIDER", 0));
            ev = env.frame(left, false);
            CHECK(has_event(ev, GuiEvent::Kind::SliderReleased, "IDC_TEST_SLIDER", 0));
        }
        ev = env.frame(left, false, {vk::kRight});  // focused by the press
        CHECK(!has_event(ev, GuiEvent::Kind::SliderReleased, "IDC_TEST_SLIDER", 1));  // a key moves it: no release
        CHECK(d->get("IDC_TEST_SLIDER")->value == 1);
        env.frame(left, false, {vk::kEnd});
        CHECK(d->get("IDC_TEST_SLIDER")->value == 100);
    }
    // List: rows, click selects (SFX), double click, keyboard, scroll.
    {
        std::vector<std::u32string> items;
        for (int i = 0; i < 20; ++i) items.push_back(U"row " + std::u32string(1, static_cast<char32_t>('A' + i)));
        d->set_items("IDC_TEST_LIST", items);
        const GuiRect r = d->control_rect(static_cast<size_t>(d->find("IDC_TEST_LIST")));
        const float rh = static_cast<float>(env.fonts.metrics(env.gui.control_font(*d, static_cast<size_t>(d->find("IDC_TEST_LIST")))).line_height) *
                         env.gui.canvas().units_per_pixel_y;
        const Vec2f row1 = env.gui.canvas().canvas_to_pixel(r.min.x + 20.0f, r.max.y - 2.0f - 1.5f * rh);
        env.sfx.clear();
        env.frame(row1, false);
        ev = env.frame(row1, true);
        CHECK(has_event(ev, GuiEvent::Kind::SelectionChanged, "IDC_TEST_LIST", 1));
        CHECK(!env.sfx.empty() && env.sfx.back() == "GUI_Common_Dialog_Listbox_Entry_Select");
        env.frame(row1, false);
        ev = env.frame(row1, true);
        CHECK(has_event(ev, GuiEvent::Kind::DoubleClicked, "IDC_TEST_LIST", 1));
        env.frame(row1, false);
        ev = env.frame(row1, false, {vk::kDown});
        CHECK(has_event(ev, GuiEvent::Kind::SelectionChanged, "IDC_TEST_LIST", 2));
        for (int i = 0; i < 25; ++i) env.frame(row1, false, {vk::kDown});
        const GuiControl* l = d->get("IDC_TEST_LIST");
        CHECK(l->selected == 19 && l->top > 0 && l->top + 3 >= 19 - 5);  // scrolled to keep the selection visible
        // #138: the list's scroll bar is its own gadget (legacy docs/re/UI.md §3.6): moving onto it from the rows hovers
        // once (staying on it does not hover again), and a press on its arrow is a Button_Press.
        const Vec2f down_arrow = env.gui.canvas().canvas_to_pixel(r.max.x - 1.0f, r.min.y + 1.0f);
        env.sfx.clear();
        env.frame(down_arrow, false);
        CHECK(env.sfx.size() == 1 && env.sfx[0] == "GUI_Common_Dialog_Button_Hilight");
        env.frame(down_arrow, false);
        CHECK(env.sfx.size() == 1);
        env.frame(down_arrow, true);
        CHECK(env.sfx.size() == 2 && env.sfx[1] == "GUI_Common_Dialog_Button_Press");
        env.frame(down_arrow, false);
        env.frame(row1, false);  // back onto the rows, then onto the bar again: a new hover
        env.sfx.clear();
        env.frame(down_arrow, false);
        CHECK(env.sfx.size() == 1 && env.sfx[0] == "GUI_Common_Dialog_Button_Hilight");
    }
    // Combo: open, pick a row, closes.
    {
        d->set_items("IDC_TEST_COMBO", {U"Rebel", U"Empire", U"Underworld"}, 0);
        const GuiRect f = d->control_rect(static_cast<size_t>(d->find("IDC_TEST_COMBO")));
        const Vec2f field = env.gui.canvas().canvas_to_pixel(f.min.x + 20.0f, f.max.y - 7.0f);  // closed field (15 units)
        env.sfx.clear();
        env.frame(field, false);
        env.frame(field, true);
        env.frame(field, false);
        CHECK(d->get("IDC_TEST_COMBO")->open);
        // hover and the open click sound like a button.
        CHECK(env.sfx.size() == 2 && env.sfx[0] == "GUI_Common_Dialog_Button_Hilight" && env.sfx[1] == "GUI_Common_Dialog_Button_Press");
        const float rh = static_cast<float>(env.fonts.metrics(env.gui.control_font(*d, static_cast<size_t>(d->find("IDC_TEST_COMBO")))).line_height) *
                         env.gui.canvas().units_per_pixel_y;
        const Vec2f row2 = env.gui.canvas().canvas_to_pixel(f.min.x + 10.0f, f.max.y - 15.0f - 2.0f - 2.5f * rh);
        // UI5 t06 (legacy docs/re/UI.md §3.6): the open drop-down is silent; coming back onto the field hovers, the closing click presses.
        env.sfx.clear();
        env.frame(row2, false);
        CHECK(env.sfx.empty());
        env.frame(field, false);
        CHECK(env.sfx.size() == 1 && env.sfx[0] == "GUI_Common_Dialog_Button_Hilight");
        env.frame(field, true);
        env.frame(field, false);
        CHECK(!d->get("IDC_TEST_COMBO")->open && env.sfx.size() == 2 && env.sfx[1] == "GUI_Common_Dialog_Button_Press");
        env.frame(field, true);  // open again for the row pick
        env.frame(field, false);
        CHECK(d->get("IDC_TEST_COMBO")->open);
        env.frame(row2, false);
        ev = env.frame(row2, true);
        env.frame(row2, false);
        CHECK(has_event(ev, GuiEvent::Kind::SelectionChanged, "IDC_TEST_COMBO", 2) && !d->get("IDC_TEST_COMBO")->open);
    }
    // Edit: typed text (WM_CHAR), VK fallback, Backspace, Enter = Submitted.
    {
        env.sfx.clear();
        env.click(*d, "IDC_TEST_EDIT");
        CHECK(!env.sfx.empty() && env.sfx.back() == "GUI_Common_Dialog_Button_Press");  // no hover sound, a press
        CHECK(std::count(env.sfx.begin(), env.sfx.end(), std::string("GUI_Common_Dialog_Button_Hilight")) == 0);
        ev = env.frame({0, 0}, false, {}, false, U"Save 1");
        CHECK(has_event(ev, GuiEvent::Kind::TextChanged, "IDC_TEST_EDIT") && d->get("IDC_TEST_EDIT")->text == U"Save 1");
        env.frame({0, 0}, false, {vk::kBack});
        env.frame({0, 0}, false, {vk::key('x')}, true);
        env.frame({0, 0}, false, {vk::key('y')});
        CHECK(d->get("IDC_TEST_EDIT")->text == U"Save Xy");
        ev = env.frame({0, 0}, false, {vk::kReturn});
        CHECK(has_event(ev, GuiEvent::Kind::Submitted, "IDC_TEST_EDIT") && ev.back().text == U"Save Xy");
    }
    // Focus: Tab order over WS_TABSTOP controls (texts / images / disabled / hidden skipped), Shift+Tab back.
    {
        d->focus("IDC_TEST_OK");
        env.frame({0, 0}, false, {vk::kTab});
        CHECK(d->focus_index() == d->find("IDC_TEST_CHECK"));  // HIDDEN invisible, OFF disabled + NOT WS_TABSTOP
        env.frame({0, 0}, false, {vk::kTab}, true);
        CHECK(d->focus_index() == d->find("IDC_TEST_OK"));
        env.frame({0, 0}, false, {vk::kTab}, true);  // wraps backwards to the last tab stop
        CHECK(d->focus_index() == d->find("IDC_TEST_EDIT"));
        // Space toggles the focused check box; Enter clicks the default button when no button is focused.
        d->focus("IDC_TEST_CHECK");
        const bool before = d->get("IDC_TEST_CHECK")->checked;
        env.frame({0, 0}, false, {vk::kSpace});
        CHECK(d->get("IDC_TEST_CHECK")->checked != before);
        ev = env.frame({0, 0}, false, {vk::kReturn});
        CHECK(has_event(ev, GuiEvent::Kind::Clicked, "IDC_TEST_OK"));
        ev = env.frame({0, 0}, false, {vk::kEscape});
        CHECK(has_event(ev, GuiEvent::Kind::Cancel, ""));
    }
    // Drawing: frame + controls + text land on the dialog's layer; deterministic.
    HudDrawList a, b;
    env.gui.build(a, env.now);
    env.gui.build(b, env.now);
    CHECK(a.total() > 30 && a.digest() == b.digest());
    CHECK(!a.items(0, HudList::Alpha).empty() && !a.items(0, HudList::Text).empty());
    // Gradient text (L_Text Top / Bottom colours).
    bool gradient = false;
    for (const HudQuad& q : a.items(0, HudList::Text)) gradient = gradient || q.gradient;
    CHECK(gradient);
}

// combo field height and drop-down scrolling, list scroll bar (arrows with art and auto-repeat, thumb
// drag, track paging, Home / End), edit boxes (ES_AUTOHSCROLL scrolling, caret placement, selection, clipboard).
// [port: Gabriel 2026-12-08] A wrapped static whose word is wider than the control narrows the text so the word stays
// whole (Win32 DT_WORDBREAK breaks only between words): TR's tech-tree labels ("Barracks", 70 units) split mid-word.
void test_static_whole_words() {
    Env env;
    GuiDialog* d = env.gui.open("IDD_TEST_WORDS");
    CHECK(d != nullptr);
    if (!d) return;
    HudDrawList dl;
    env.gui.build(dl, env.now);
    std::vector<float> rows;
    for (uint32_t l = 0; l < kHudLayers; ++l)
        for (const HudQuad& q : dl.items(l, HudList::Text)) {
            bool seen = false;
            for (float y : rows) seen = seen || std::fabs(y - q.min.y) < 1.0f;
            if (!seen) rows.push_back(q.min.y);
        }
    std::printf("static whole words: %zu rows\n", rows.size());
    CHECK(rows.size() == 2);  // "Barracks" / "Hangar"
}

// #2254 (0x26e460 [H]): an empty line in a static takes no room (TR's Fleet Builder description has one per faction).
void test_static_empty_lines() {
    Env env;
    GuiDialog* d = env.gui.open("IDD_TEST_WIDGETS");
    CHECK(d != nullptr);
    if (!d) return;
    const auto drawn = [&](std::u32string text, int32_t fit_lines) {
        d->set_text("IDC_CAMPAIGN_DESCRIPTION", std::move(text));
        d->get("IDC_CAMPAIGN_DESCRIPTION")->fit_lines = fit_lines;
        HudDrawList dl;
        env.gui.build(dl, env.now);
        std::vector<std::pair<float, float>> at;
        for (const HudQuad& q : dl.items(0, HudList::Text)) at.emplace_back(q.min.x, q.min.y);
        return at;
    };
    for (const int32_t fit : {0, 3}) {
        const auto plain = drawn(U"First\nSecond", fit);
        CHECK(plain.size() >= 11 && drawn(U"\nFirst\n\n\nSecond\n\n", fit) == plain);
    }
}

void test_widgets_ui5() {
    Env env;
    GuiDialog* d = env.gui.open("IDD_TEST_WIDGETS");
    CHECK(d != nullptr);
    if (!d) return;
    const auto ci = static_cast<size_t>(d->find("IDC_W_COMBO"));
    const auto li = static_cast<size_t>(d->find("IDC_W_LIST"));
    env.frame({1000, 700}, false);
    // Combo: the closed field is the skin's 25-unit pop-down button height (legacy docs/re/UI.md §3.7.1), not 15.
    CHECK(std::fabs(env.gui.combo_field_height(*d, ci) - 25.0f) < 1e-3f && std::fabs((*d)[ci].field_height - 25.0f) < 1e-3f);
    std::vector<std::u32string> many;
    for (int k = 0; k < 30; ++k) many.push_back(U"fps " + std::u32string(1, U'A' + static_cast<char32_t>(k)));
    d->set_items("IDC_W_COMBO", many, 0);
    const GuiRect cr = d->control_rect(ci);
    const Vec2f field = env.at({cr.min.x + 20.0f, cr.max.y - 20.0f});  // inside the 25-unit field, below the old 15
    env.frame(field, false);
    env.frame(field, true);
    env.frame(field, false);
    CHECK((*d)[ci].open);
    GuiManager::ScrollBar sb = env.gui.scroll_bar(*d, ci);
    const int32_t rows = env.gui.combo_rows(*d, ci);
    CHECK(sb.active && rows < 30 && sb.vis == rows && sb.max_top == 30 - rows && (*d)[ci].top == 0);
    // Wheel over the drop-down scrolls it (3 rows a notch), still open.
    env.frame(env.at({Env::mid(sb.col).x - 30.0f, Env::mid(sb.col).y}), false);
    env.wheel = -1.0f;
    env.frame(env.at({Env::mid(sb.col).x - 30.0f, Env::mid(sb.col).y}), false);
    CHECK((*d)[ci].top == std::min(3, sb.max_top) && (*d)[ci].open);
    // Down arrow: one row on the press, auto-repeat after the delay while held; the drop-down stays open.
    sb = env.gui.scroll_bar(*d, ci);
    const int32_t t0 = (*d)[ci].top;
    env.frame(env.at(Env::mid(sb.down)), false);
    env.frame(env.at(Env::mid(sb.down)), true);
    CHECK((*d)[ci].top == t0 + 1 && (*d)[ci].open);
    for (int k = 0; k < 6; ++k) env.frame(env.at(Env::mid(sb.down)), true);  // 0.30 s: below the 0.4 s delay
    CHECK((*d)[ci].top == t0 + 1);
    for (int k = 0; k < 6; ++k) env.frame(env.at(Env::mid(sb.down)), true);
    CHECK((*d)[ci].top > t0 + 2);
    env.frame(env.at(Env::mid(sb.down)), false);
    CHECK((*d)[ci].open);
    // Thumb drag to the top.
    sb = env.gui.scroll_bar(*d, ci);
    env.frame(env.at(Env::mid(sb.thumb)), false);
    env.frame(env.at(Env::mid(sb.thumb)), true);
    env.frame(env.at({Env::mid(sb.thumb).x, sb.up.min.y + 50.0f}), true);
    CHECK((*d)[ci].top == 0);
    env.frame(env.at({Env::mid(sb.thumb).x, sb.up.min.y + 50.0f}), false);
    // A row of the scrolled list: scroll by 5 with the wheel, click the second visible row -> item top + 1.
    env.wheel = -2.0f;
    env.frame(env.at({Env::mid(sb.col).x - 30.0f, Env::mid(sb.col).y}), false);
    const int32_t top = (*d)[ci].top;
    CHECK(top == std::min(6, sb.max_top));
    {
        const float rh = static_cast<float>(env.fonts.metrics(env.gui.control_font(*d, ci)).line_height) * env.gui.canvas().units_per_pixel_y;
        const Vec2f row = env.at({cr.min.x + 10.0f, cr.max.y - 25.0f - 2.0f - 1.5f * rh});
        env.frame(row, false);
        std::vector<GuiEvent> ev = env.frame(row, true);
        env.frame(row, false);
        CHECK(has_event(ev, GuiEvent::Kind::SelectionChanged, "IDC_W_COMBO", top + 1) && !(*d)[ci].open);
    }
    // Opening again scrolls to the selection; End / Home keys.
    env.frame(field, true);
    env.frame(field, false);
    CHECK((*d)[ci].open && (*d)[ci].top == std::min(top + 1, sb.max_top));
    env.frame(field, false, {vk::kEnd});
    CHECK((*d)[ci].selected == 29 && (*d)[ci].top == sb.max_top);
    env.frame(field, false, {vk::kHome});
    CHECK((*d)[ci].selected == 0 && (*d)[ci].top == 0);
    env.frame(field, false, {vk::kEscape});
    CHECK(!(*d)[ci].open);

    // List: 50 rows, scroll column = the Scroll_Up_Button art width (16), not a fixed 12.
    std::vector<std::u32string> rowsv;
    for (int k = 0; k < 50; ++k) rowsv.push_back(U"row " + std::u32string(1, U'0' + static_cast<char32_t>(k % 10)));
    d->set_items("IDC_W_LIST", rowsv);
    sb = env.gui.scroll_bar(*d, li);
    CHECK(sb.active && std::fabs(sb.col.width() - 16.0f) < 1e-3f && sb.max_top == 50 - sb.vis);
    // Arrow art: mouse-over under the cursor, pressed while held.
    auto has_tex = [&](const char* tex, uint32_t layer) {
        const AtlasEntry* e = env.atlas.find(tex);
        HudDrawList dl;
        env.gui.build(dl, env.now);
        for (const HudQuad& q : dl.items(layer, HudList::Alpha))
            if (e && q.page == kHudPageAtlas && std::fabs(q.uv0.x - static_cast<float>(e->x) / 256.0f) < 1e-4f) return true;
        return false;
    };
    // #1624 The wide strip has a square indicator on the left and transparent space for a label.
    env.click(*d, "IDC_RADIO_CUSTOM_MEDIUM");
    HudDrawList radios;
    env.gui.build(radios, env.now);
    bool cropped = false;
    for (const HudQuad& q : radios.items(0, HudList::Alpha))
        if (q.page == kHudPageAtlas && q.uv0.x == 70.0f / 256 && q.uv0.y == 64.0f / 256)
            cropped |= q.uv1.x == 93.0f / 256;
    CHECK(cropped);
    // A skin missing its own off state keeps the compact fallback (#1541).
    env.click(*d, "IDC_RADIO_CUSTOM_HARD");
    CHECK(d->get("IDC_RADIO_CUSTOM_HARD")->checked && has_tex("compact.tga", 0));
    env.gui.resize(1280, 720);
    CHECK(has_tex("compact.tga", 0));
    d->set_text("IDC_CAMPAIGN_DESCRIPTION", U"First\nSecond\nThird\nFourth\nFifth\nSixth");
    const auto header = d->control_rect(static_cast<size_t>(d->find("IDC_DIFFICULT_HEADER")));
    const auto description = d->control_rect(static_cast<size_t>(d->find("IDC_CAMPAIGN_DESCRIPTION")));
    HudDrawList staging;
    env.gui.build(staging, env.now);
    int glyphs = 0;
    for (const HudQuad& q : staging.items(0, HudList::Text))
        if (q.max.y <= description.max.y && q.min.x >= description.min.x && q.max.x <= description.max.x) {
            CHECK(q.min.y >= header.max.y - 1.0f);
            ++glyphs;
        }
    CHECK(glyphs > 0);
    env.gui.resize(1024, 768);
    env.click(*d, "IDC_RADIO_CUSTOM_EASY");
    CHECK(d->get("IDC_RADIO_CUSTOM_EASY")->checked && has_tex("wide.tga", 0) && !has_tex("compact.tga", 0));
    env.frame(env.at(Env::mid(sb.down)), false);
    CHECK(has_tex("i_test_scroll_down_mouse_over.tga", 0) && !has_tex("i_test_scroll_down_pressed.tga", 0));
    env.frame(env.at(Env::mid(sb.down)), true);
    CHECK((*d)[li].top == 1 && has_tex("i_test_scroll_down_pressed.tga", 0));
    for (int k = 0; k < 14; ++k) env.frame(env.at(Env::mid(sb.down)), true);  // 0.7 s held: repeats
    CHECK((*d)[li].top > 3);
    env.frame(env.at(Env::mid(sb.down)), false);
    env.frame({1000, 700}, false);
    CHECK(has_tex("i_test_scroll_down.tga", 0) && !has_tex("i_test_scroll_down_mouse_over.tga", 0));
    // Thumb drag to the bottom, then back to the top; the list does not select a row meanwhile.
    sb = env.gui.scroll_bar(*d, li);
    env.frame(env.at(Env::mid(sb.thumb)), false);
    env.frame(env.at(Env::mid(sb.thumb)), true);
    env.frame(env.at({Env::mid(sb.thumb).x, sb.down.max.y - 1.0f}), true);
    CHECK((*d)[li].top == sb.max_top && (*d)[li].selected == -1);
    env.frame(env.at({Env::mid(sb.thumb).x, sb.up.min.y + 200.0f}), true);
    CHECK((*d)[li].top == 0);
    env.frame(env.at({Env::mid(sb.thumb).x, sb.up.min.y + 200.0f}), false);
    // Track below the thumb: one page.
    sb = env.gui.scroll_bar(*d, li);
    env.frame(env.at({Env::mid(sb.col).x, sb.down.max.y + 2.0f}), true);
    env.frame(env.at({Env::mid(sb.col).x, sb.down.max.y + 2.0f}), false);
    CHECK((*d)[li].top == sb.vis && (*d)[li].selected == -1);
    // Home / End on the focused list.
    d->focus("IDC_W_LIST");
    env.frame({1000, 700}, false, {vk::kEnd});
    CHECK((*d)[li].selected == 49 && (*d)[li].top == sb.max_top);
    env.frame({1000, 700}, false, {vk::kHome});
    CHECK((*d)[li].selected == 0 && (*d)[li].top == 0);

    // Edit with ES_AUTOHSCROLL: long text scrolls (not squeezed), the caret stays in view.
    const auto ei = static_cast<size_t>(d->find("IDC_W_EDIT"));
    const std::u32string longt = U"abcdefghijklmnopqrstuvwxyz0123456789";
    env.click(*d, "IDC_W_EDIT");
    env.frame({0, 0}, false, {}, false, longt);
    CHECK((*d)[ei].text == longt && (*d)[ei].caret == longt.size() && (*d)[ei].scroll_x > 0);
    env.frame({0, 0}, false, {vk::kHome});
    CHECK((*d)[ei].caret == 0 && (*d)[ei].scroll_x == 0);
    // A click puts the caret near the cursor, not at the end.
    const GuiRect er = d->control_rect(ei);
    env.frame(env.at({er.min.x + 6.0f, Env::mid(er).y}), false);
    env.frame(env.at({er.min.x + 6.0f, Env::mid(er).y}), true);
    env.frame(env.at({er.min.x + 6.0f, Env::mid(er).y}), false);
    CHECK((*d)[ei].caret <= 1);
    env.frame(env.at({Env::mid(er).x, Env::mid(er).y}), true);
    env.frame(env.at({Env::mid(er).x, Env::mid(er).y}), false);
    const size_t mid_caret = (*d)[ei].caret;
    CHECK(mid_caret > 1 && mid_caret < longt.size());
    // Drag selects from the press point.
    env.frame(env.at({er.min.x + 6.0f, Env::mid(er).y}), true);
    env.frame(env.at({er.max.x - 4.0f, Env::mid(er).y}), true);
    env.frame(env.at({er.max.x - 4.0f, Env::mid(er).y}), false);
    CHECK((*d)[ei].sel_anchor <= 1 && (*d)[ei].caret > (*d)[ei].sel_anchor + 1);
    // Typing replaces the selection.
    std::vector<GuiEvent> ev = env.frame({0, 0}, false, {}, false, U"Z");
    const size_t removed = (*d)[ei].caret;  // caret after "Z"
    CHECK(has_event(ev, GuiEvent::Kind::TextChanged, "IDC_W_EDIT") && (*d)[ei].text.size() < longt.size() && removed >= 1 &&
          (*d)[ei].text[removed - 1] == U'Z');
    // Shift+Home selects to the start, Backspace deletes the selection.
    env.frame({0, 0}, false, {vk::kHome}, true);
    CHECK((*d)[ei].caret == 0 && (*d)[ei].sel_anchor == removed);
    env.frame({0, 0}, false, {vk::kBack});
    CHECK((*d)[ei].text == longt.substr(longt.size() - ((*d)[ei].text.size())) && (*d)[ei].text.front() != U'Z' && (*d)[ei].caret == 0);
    // Clipboard (manager-private): Ctrl+A, Ctrl+C, End, Ctrl+V doubles the text; Ctrl+X empties it.
    d->set_text("IDC_W_EDIT", U"abc");
    env.ctrl = true;
    env.frame({0, 0}, false, {vk::key('a')});
    env.frame({0, 0}, false, {vk::key('c')});
    env.ctrl = false;
    env.frame({0, 0}, false, {vk::kEnd});
    env.ctrl = true;
    env.frame({0, 0}, false, {vk::key('v')});
    CHECK((*d)[ei].text == U"abcabc");  // no 'v' typed by the VK fallback while Ctrl is down
    env.frame({0, 0}, false, {vk::key('a')});
    env.frame({0, 0}, false, {vk::key('x')});
    env.ctrl = false;
    CHECK((*d)[ei].text.empty());
    // Host clipboard hooks.
    std::u32string host = U"from host";
    env.gui.set_clipboard([&] { return host; }, [&](std::u32string_view t) { host = std::u32string(t); });
    env.frame({0, 0}, false, {vk::kInsert}, true);  // Shift+Insert pastes
    CHECK((*d)[ei].text == U"from host");
    env.frame({0, 0}, false, {vk::kHome}, true);  // select all backwards
    env.ctrl = true;
    env.frame({0, 0}, false, {vk::kInsert});  // Ctrl+Insert copies
    env.ctrl = false;
    CHECK(host == U"from host");
    // Without ES_AUTOHSCROLL typing stops at the field width.
    env.click(*d, "IDC_W_EDIT_FIXED");
    env.frame({0, 0}, false, {}, false, longt);
    const GuiControl& fx = (*d)[static_cast<size_t>(d->find("IDC_W_EDIT_FIXED"))];
    CHECK(!fx.text.empty() && fx.text.size() < longt.size() && fx.scroll_x == 0 && longt.starts_with(fx.text));
    // Drawing stays deterministic with the scrolled / selected states.
    HudDrawList a, b;
    env.gui.build(a, env.now);
    env.gui.build(b, env.now);
    CHECK(a.digest() == b.digest());
    // a dialog tooltip sits below-right of the cursor, flips at the right / bottom edge and stays on screen.
    {
        const HudCanvas& cv = env.gui.canvas();
        const float hw = 0.5f * cv.width, hh = 0.5f * cv.height;
        const Vec2f size{120.0f, 30.0f};
        const GuiRect mid = env.gui.tooltip_box({0.0f, 0.0f}, size);
        CHECK(mid.min.x > 0.0f && mid.max.y < 0.0f && std::fabs(mid.width() - size.x) < 1e-3f);
        const GuiRect corner = env.gui.tooltip_box({hw - 5.0f, -hh + 5.0f}, size);  // bottom-right corner
        CHECK(corner.max.x <= hw + 1e-3f && corner.min.y >= -hh - 1e-3f && corner.max.x < hw - 5.0f && corner.min.y > -hh + 5.0f);
        const GuiRect huge = env.gui.tooltip_box({0.0f, 0.0f}, {cv.width + 50.0f, 10.0f});  // wider than the screen: left edge
        CHECK(std::fabs(huge.min.x + hw) < 1e-3f);
    }
}

// mcx4 t07 (legacy docs/re/MCX4_RE_ANSWERS_GALACTIC.md Q7.3): Is_Listed false hides a custom (conquest) campaign from the
// setup list; story and tutorial entries stay (retail starts story campaigns by name, its tutorial list ignores the flag).
// #695 (0x943c0 -> 0xfb950 -> 0x478f90): the conquest list takes every listed single-player set whatever its
// Supports_Custom_Settings (AotR's conquests all say False); an Is_Multiplayer campaign is in neither list.
// ledger: verifies Campaign.Is_Listed
void test_campaign_menu_is_listed() {
    auto def = [](const char* name, const char* set, bool custom, const char* listed) {
        data::CampaignDef c;
        c.name = name;
        c.campaign_set = set;
        c.starting_active_player = "Rebel";
        c.raw.emplace_back("Supports_Custom_Settings", custom ? "True" : "False");
        if (listed) c.raw.emplace_back("Is_Listed", listed);
        return c;
    };
    data::CampaignDef defs[] = {def("GC_Shown", "Set_Shown", true, nullptr), def("GC_Hidden", "Set_Hidden", true, "False"),
                                      def("GC_Yes", "Set_Yes", true, "yes"), def("Story_Hidden", "Story", false, "False"),
                                      def("Tutorial_Hidden", "Tutorial_One", true, "false"), def("Conquest", "Set_Conquest", false, nullptr),
                                      def("MP_Conquest", "Set_MP", true, nullptr)};
    std::vector<const data::CampaignDef*> sorted;
    for (data::CampaignDef& c : defs) {
        if (c.name == "MP_Conquest") c.raw.emplace_back("Is_Multiplayer", " Yes ");
        if (c.name == "Tutorial_Hidden") c.raw.emplace_back("Tutorial", "true");
        sorted.push_back(&c);
    }
    const CampaignMenu m = build_campaign_menu(std::span<const data::CampaignDef* const>(sorted));
    CHECK(m.custom.size() == 3u && m.custom[0].set == "Set_Shown" && m.custom[1].set == "Set_Yes" && m.custom[2].set == "Set_Conquest");
    CHECK(!m.custom[2].custom);  // Supports_Custom_Settings is kept for the set
    CHECK(m.story.size() == 2u && m.story[0].set == "Story" && m.story[1].set == "Set_Conquest" && m.tutorials.size() == 1u);
}

void test_campaign_menu_fields() {
    const auto def = [](const char* name, const char* set, const char* custom) {
        data::CampaignDef c;
        c.name = name;
        c.campaign_set = set;
        c.starting_active_player = " Rebel ";
        if (custom) c.raw.emplace_back("Supports_Custom_Settings", custom);
        return c;
    };
    data::CampaignDef defs[] = {def("First", " Z\t", " True "), def("Duplicate", "Z", "yes"), def("A", "  ", " YES "),
                                def("One", "B", " 1 "), def("Short", "C", "Y"), def("Word", "D", "Tomorrow"),
                                def("Absent", "", nullptr), def("Learn", " Tutorial ", " y ")};
    defs[7].raw.emplace_back("Tutorial", " Tomorrow ");  // unlike custom settings, accepts an initial T
    std::vector<const data::CampaignDef*> sorted;
    for (const auto& c : defs) sorted.push_back(&c);
    const CampaignMenu m = build_campaign_menu(std::span<const data::CampaignDef* const>(sorted));
    CHECK(m.custom.size() == 6u);
    if (m.custom.size() != 6u) return;
    CHECK(m.custom[0].set == "Z" && m.custom[0].custom && m.custom[0].factions.size() == 1u &&
          m.custom[0].factions[0].campaign == "First");
    CHECK(m.custom[1].set == "A" && m.custom[1].custom && m.custom[2].set == "B" && m.custom[2].custom);
    CHECK(!m.custom[3].custom && !m.custom[4].custom && !m.custom[5].custom);
    CHECK(m.story.size() == 3u && m.story[0].set == "C" && m.story[1].set == "D" && m.story[2].set == "Absent");
    CHECK(m.tutorials.size() == 1u && m.tutorials[0].set == "Tutorial" && !m.tutorials[0].custom);
}

// The tutorial list (IDD_SELECT_TUTORIAL_DIALOG, opener 0xe4300 [H]) takes the campaigns whose Tutorial bool (+0x260) is set,
// whatever their Campaign_Set is named. Thrawn's Revenge's Galactic Conquest button opens that dialog, and its only entry
// is GCMenu_Rebel (set GCMenu, Tutorial true, Supports_Custom_Settings True); a "Tutorial..." set without the flag is not
// a tutorial.
// ledger: verifies Campaign.Tutorial
void test_campaign_menu_tutorial_flag() {
    auto def = [](const char* name, const char* set, const char* tutorial) {
        data::CampaignDef c;
        c.name = name;
        c.campaign_set = set;
        c.starting_active_player = "Rebel";
        c.text_id = "Galactic Conquest Selection Menu";
        c.raw.emplace_back("Supports_Custom_Settings", "True");
        if (tutorial) c.raw.emplace_back("Tutorial", tutorial);
        return c;
    };
    data::CampaignDef defs[] = {def("GCMenu_Rebel", "GCMenu", "true"), def("Tutorial_Named", "Tutorial_Named_Set", nullptr),
                                def("Tutorial_Off", "Tutorial_Off_Set", "false"), def("Flag_T", "Set_T", " T ")};
    std::vector<const data::CampaignDef*> sorted;
    for (data::CampaignDef& c : defs) sorted.push_back(&c);
    const CampaignMenu m = build_campaign_menu(std::span<const data::CampaignDef* const>(sorted));
    CHECK(m.tutorials.size() == 2u && m.tutorials[0].set == "GCMenu" && m.tutorials[1].set == "Set_T");
    CHECK(m.tutorials[0].factions.size() == 1u && m.tutorials[0].factions[0].campaign == "GCMenu_Rebel");
    CHECK(m.tutorials[0].text_id == "Galactic Conquest Selection Menu");
    CHECK(m.custom.size() == 2u && m.custom[0].set == "Tutorial_Named_Set" && m.custom[1].set == "Tutorial_Off_Set");
}

// #452 (docs/re/SINGLE_PLAYER_DIALOGS.md "IDD_MAIN_CAMPAIGN_DIALOG", retail FoC 0xe9920 / 0xc4d90 / 0xc5250 [H]): FoC's New
// Campaign dialog (its .rc controls, plus a close button the opener hides) and the tutorial list the question can open.
const char* kMainCampaignRc = R"RC(
IDD_MAIN_CAMPAIGN_DIALOG DIALOGEX 0, 0, 918, 743
STYLE DS_SETFONT | DS_MODALFRAME | DS_FIXEDSYS | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "MS Shell Dlg", 400, 0, 0x1
BEGIN
    CONTROL         "",IDC_RADIO_EASY,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,373,525,124,19
    CONTROL         "",IDC_RADIO_MEDIUM,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,373,565,144,19
    CONTROL         "",IDC_RADIO_HARD,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,373,605,137,19
    PUSHBUTTON      "TEXT_BUTTON_BACK",IDC_CANCEL_BUTTON,280,689,169,28
    CONTROL         "",IDC_LOAD_FACTION_A_PROGRESS,"msctls_progress32",WS_BORDER,281,734,357,9
    PUSHBUTTON      "TEXT_BUTTON_START_GAME",IDC_MAIN_CAMPAIGN_START,469,689,169,28
    PUSHBUTTON      "X",IDC_DIALOG_CLOSE_BUTTON,880,10,20,20
END

IDD_SELECT_TUTORIAL_DIALOG DIALOGEX 0, 0, 660, 390
STYLE DS_SETFONT | DS_MODALFRAME | DS_FIXEDSYS | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "MS Shell Dlg", 400, 0, 0x1
BEGIN
    PUSHBUTTON      "TEXT_BUTTON_CANCEL",IDC_CANCEL_BUTTON,32,346,168,18
    PUSHBUTTON      "TEXT_BUTTON_START_GAME",IDC_PLAY_BUTTON,466,346,167,18
    LISTBOX         IDC_STAGING_MAP_LIST,31,40,397,178,LBS_SORT | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    LTEXT           "",IDC_CAMPAIGN_DESCRIPTION,46,231,580,93
END
)RC";

// #1036: retail's two-button message box (GUIDialogs.rc), which asks TEXT_SUGGEST_TUTORIAL in retail's capture.
const char* kSuggestBoxRc = R"RC(
IDD_DIALOG_BOX2 DIALOGEX 0, 0, 620, 151
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    LTEXT           "TEXT_CAPTION",IDC_CAPTION,12,12,594,15
    PUSHBUTTON      "TEXT_BUTTON",IDC_DIALOG_BOX_BUTTON_LEFT,7,112,128,24
    PUSHBUTTON      "TEXT_BUTTON",IDC_DIALOG_BOX_BUTTON_RIGHT,478,112,128,24
    LTEXT           "USER STRING 1 HERE",IDC_USER_TEXT_STRING_1,12,44,594,8
    LTEXT           "USER STRING 2 HERE",IDC_USER_TEXT_STRING_2,12,62,594,8
    LTEXT           "USER STRING 3 HERE",IDC_USER_TEXT_STRING_3,12,80,594,8
END
)RC";

void test_main_campaign() {
    Env env;
    CHECK(env.script.merge(kMainCampaignRc) && env.gui.has_dialog("IDD_MAIN_CAMPAIGN_DIALOG"));
    env.text.add("TEXT_SUGGEST_TUTORIAL", u"Play the tutorial first?");
    env.text.add("TEXT_TUTORIAL_ONE_DESCRIPTION", u"Learn to fly.");
    CampaignMenu menu;
    {
        CampaignSetInfo story;
        story.set = "Underworld_Story";
        story.factions = {{"Full_Story_Campaign_Underworld", "Underworld"}};
        menu.story.push_back(story);
        CampaignSetInfo tut;
        tut.set = "Tutorial_One";
        tut.description_text = "TEXT_TUTORIAL_ONE_DESCRIPTION";
        tut.factions = {{"Tutorial_One_Campaign", "Rebel"}};
        menu.tutorials.push_back(tut);
    }
    std::string played;  // the profile's TutorialsPlayed
    MenuProviders p;
    p.tutorials_played = [&] { return played; };
    std::vector<MenuAction> acts;
    const auto single_player = [&](FrontEnd& fe) {
        fe.show_main_menu();
        fe.update(env.click(*env.gui.top(), "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"), env.last, acts);
        CHECK(fe.top() == "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG");
    };
    {  // #1036: data without retail's two-button box asks in the quit box, as before; Esc closes it
        FrontEnd fe;
        fe.init(env.gui, menu, p);
        single_player(fe);
        fe.update(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"), env.last, acts);
        CHECK(fe.top() == "IDD_DIALOG_BOX_QUIT_CONFIRM");
        fe.update(env.frame({0, 0}, false, {vk::kEscape}), env.last, acts);
        CHECK(fe.top() == "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG");
    }
    CHECK(env.script.merge(kSuggestBoxRc) && env.gui.has_dialog("IDD_DIALOG_BOX2"));
    {  // the first click (TutorialsPlayed empty) asks; No opens the dialog. Later clicks open it directly.
        FrontEnd fe;
        fe.init(env.gui, menu, p);
        auto step = [&](std::vector<GuiEvent> ev) { fe.update(ev, env.last, acts); };
        single_player(fe);
        acts.clear();
        step(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"));
        // #1036: retail asks in its wide two-button box (Yes left, No right); the caption reaches down over the empty user
        // lines to just above the buttons, so the sentence word-wraps inside the box.
        CHECK(fe.top() == "IDD_DIALOG_BOX2");
        if (fe.top() != "IDD_DIALOG_BOX2") return;
        {
            const GuiDialog& q = *env.gui.top();
            CHECK(q.get("IDC_CAPTION")->text == U"Play the tutorial first?");
            const GuiRect cap = q.control_rect(static_cast<size_t>(q.find("IDC_CAPTION")));
            const GuiRect yes = q.control_rect(static_cast<size_t>(q.find("IDC_DIALOG_BOX_BUTTON_LEFT")));
            const GuiRect box = q.rect();
            CHECK(cap.min.x >= box.min.x && cap.max.x <= box.max.x && cap.max.y <= box.max.y);  // inside the box
            CHECK(cap.min.y > yes.max.y && cap.min.y - yes.max.y < 10.0f);                     // down to above the buttons
            CHECK(cap.height() > 60.0f);                                                         // room for several lines
            for (const char* u : {"IDC_USER_TEXT_STRING_1", "IDC_USER_TEXT_STRING_2", "IDC_USER_TEXT_STRING_3"}) CHECK(!q.get(u)->visible);
        }
        CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::TutorialSuggested);  // the host writes "-1" and saves
        played = "-1";
        step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_RIGHT"));  // No
        CHECK(fe.top() == "IDD_MAIN_CAMPAIGN_DIALOG" && env.gui.open_count() == 1);
        if (fe.top() != "IDD_MAIN_CAMPAIGN_DIALOG") return;
        GuiDialog* mc = env.gui.top();
        CHECK(mc->get("IDC_RADIO_MEDIUM")->checked && !mc->get("IDC_RADIO_EASY")->checked && !mc->get("IDC_RADIO_HARD")->checked);
        CHECK(!mc->get("IDC_DIALOG_CLOSE_BUTTON")->visible && !mc->get("IDC_LOAD_FACTION_A_PROGRESS")->visible);
        step(env.frame({0, 0}, false, {vk::kEscape}));  // Esc: back to the single player menu
        CHECK(fe.top() == "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG");
        acts.clear();
        step(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"));
        CHECK(fe.top() == "IDD_MAIN_CAMPAIGN_DIALOG" && acts.empty());
        if (fe.top() != "IDD_MAIN_CAMPAIGN_DIALOG") return;
        mc = env.gui.top();
        CHECK(mc->get("IDC_RADIO_MEDIUM")->checked);
        step(env.click(*mc, "IDC_RADIO_HARD"));
        CHECK(mc->get("IDC_RADIO_HARD")->checked && !mc->get("IDC_RADIO_MEDIUM")->checked);
        step(env.click(*mc, "IDC_MAIN_CAMPAIGN_START"));
        CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::StartCampaign &&
              acts[0].campaign == "Full_Story_Campaign_Underworld" && acts[0].faction == "Underworld" && acts[0].difficulty == 2);
        fe.update(std::vector<GuiEvent>{GuiEvent{GuiEvent::Kind::Clicked, "IDD_MAIN_CAMPAIGN_DIALOG", "IDC_MAIN_CAMPAIGN_START"}}, env.last,
                  acts);
        CHECK(acts.size() == 1);  // started once
        CHECK(!mc->get("IDC_CANCEL_BUTTON")->visible && !mc->get("IDC_MAIN_CAMPAIGN_START")->visible &&
              mc->get("IDC_LOAD_FACTION_A_PROGRESS")->visible);
        single_player(fe);  // Back (IDC_CANCEL_BUTTON) returns to the single player menu; the dialog reopens on Medium
        step(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"));
        CHECK(fe.top() == "IDD_MAIN_CAMPAIGN_DIALOG");
        if (fe.top() != "IDD_MAIN_CAMPAIGN_DIALOG") return;
        CHECK(env.gui.top()->get("IDC_RADIO_MEDIUM")->checked &&
              env.gui.top()->get("IDC_CANCEL_BUTTON")->visible);
        step(env.click(*env.gui.top(), "IDC_CANCEL_BUTTON"));
        CHECK(fe.top() == "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG");
    }
    {  // a profile that was asked before (TutorialsPlayed "-1"), or no provider: straight to the dialog, Medium, Hard + Start
        for (const bool provider : {true, false}) {
            played = "-1";
            MenuProviders q = p;
            if (!provider) q.tutorials_played = nullptr;
            FrontEnd fe;
            fe.init(env.gui, menu, q);
            single_player(fe);
            acts.clear();
            fe.update(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"), env.last, acts);
            CHECK(fe.top() == "IDD_MAIN_CAMPAIGN_DIALOG" && acts.empty());
            if (fe.top() != "IDD_MAIN_CAMPAIGN_DIALOG") return;
            GuiDialog* mc = env.gui.top();
            CHECK(mc->get("IDC_RADIO_MEDIUM")->checked);
            fe.update(env.click(*mc, "IDC_RADIO_HARD"), env.last, acts);
            fe.update(env.click(*mc, "IDC_MAIN_CAMPAIGN_START"), env.last, acts);
            CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::StartCampaign && acts[0].difficulty == 2);
        }
    }
    {  // Yes opens the tutorial list
        played.clear();
        FrontEnd fe;
        fe.init(env.gui, menu, p);
        single_player(fe);
        fe.update(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"), env.last, acts);
        CHECK(fe.top() == "IDD_DIALOG_BOX2");
        acts.clear();
        fe.update(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_LEFT"), env.last, acts);  // Yes
        CHECK(fe.top() == "IDD_SELECT_TUTORIAL_DIALOG" && env.gui.open_count() == 1 && acts.empty());
        // 0xe4c70 [H]: the selected campaign's Description_Text
        CHECK(env.gui.top()->get("IDC_CAMPAIGN_DESCRIPTION")->text == U"Learn to fly.");
        // the front end remembers it asked, even before the host's profile says so
        single_player(fe);
        fe.update(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"), env.last, acts);
        CHECK(fe.top() == "IDD_MAIN_CAMPAIGN_DIALOG");
    }
    {  // [port] (docs/DECISIONS.md "Front-end and skirmish choices") data without Full_Story_Campaign_Underworld (EaW, mods)
        // keep the story-set list, without the question.
        played.clear();
        CampaignMenu eaw;
        CampaignSetInfo story;
        story.set = "Galactic_Civil_War";
        story.factions = {{"Story_Rebel", "Rebel"}, {"Story_Empire", "Empire"}};
        eaw.story.push_back(story);
        FrontEnd fe;
        fe.init(env.gui, eaw, p);
        single_player(fe);
        acts.clear();
        fe.update(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"), env.last, acts);
        CHECK(fe.top() == "IDD_CAMPAIGN_SELECTION_DIALOG" && acts.empty());
    }
}

void test_menus() {
    Env env;
    CampaignMenu menu;
    {
        CampaignSetInfo story;
        story.set = "Galactic_Civil_War";
        story.text_id = "TEXT_STORY";
        story.factions = {{"Story_Rebel", "Rebel"}, {"Story_Empire", "Empire"}};
        menu.story.push_back(story);
    }
    std::vector<SaveGameInfo> saves = {{"save_a", U"Save A"}, {"save_b", U"Save B"}};
    HotkeyTable keys;
    Bindings binds;
    MenuProviders p;
    p.saves = [&] { return saves; };
    bool exists = false;     // N1 / t09: the save_exists answer
    std::u32string blocker;  // N1 / t09: the save_blocker answer
    p.save_exists = [&](const std::string&) { return exists; };
    p.save_blocker = [&] { return blocker; };
    p.audio = [] { return AudioVolumes{0.5f, 1.0f, 1.0f, 0.25f, true}; };
    p.hotkeys = &keys;
    p.bindings = &binds;
    FrontEnd fe;
    fe.init(env.gui, menu, p);
    fe.show_main_menu();
    std::vector<MenuAction> acts;
    auto step = [&](std::vector<GuiEvent> ev) {
        fe.update(ev, env.last, acts);
    };
    CHECK(fe.top() == "IDD_MAIN_MENU_DIALOG");
    GuiDialog* mm = env.gui.top();
    CHECK(!mm->get("IDC_MAIN_MENU_PLAY_DEMO")->visible && mm->get("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES")->visible);
    {  // multiplayer is out of scope: its button is hidden and Load Game / Options / Exit move up one slot each
        CHECK(!mm->get("IDC_MAIN_MENU_MULTIPLAYER")->visible);
        auto top_of = [&](const char* id) { return mm->control_rect(static_cast<size_t>(mm->find(id))).max.y; };
        CHECK(top_of("IDC_LOAD_GAME_MAIN") == top_of("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES") - 36.0f);  // the old 598 slot
        CHECK(top_of("IDC_OPTIONS") == top_of("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES") - 72.0f);         // 634
        CHECK(top_of("IDC_MAIN_MENU_EXIT2") == top_of("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES") - 108.0f);  // 670
        CHECK(mm->get("IDC_MENU_CREDITS")->offset.y == 0.0f && mm->get("IDC_MENU_PETRO_LOGO")->offset.y == 0.0f);
    }
    step(env.click(*mm, "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"));
    CHECK(fe.top() == "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG" && env.gui.open_count() == 1);
    CHECK(!env.gui.top()->get("IDC_DEBUG_LOAD_SKIRMISH_MAP_BUTTON")->visible);
    {  // UI5 t08 (legacy docs/re/UI.md §4.5 Hint list): hidden until a button is hovered, then "Hint_<id>" (a blank row without one)
        GuiDialog* sp = env.gui.top();
        CHECK(!sp->get("IDC_HINT_LIST")->visible);
        step(env.frame(env.px_of(*sp, "IDC_SKIRMISH_GAMES_BUTTON"), false));
        const GuiControl* hl = sp->get("IDC_HINT_LIST");
        CHECK(hl->visible && hl->items.size() == 1 && hl->items[0] == U"Fight a single battle.");
        step(env.frame(env.px_of(*sp, "IDC_BACK_BUTTON_MAIN"), false));
        CHECK(hl->visible && hl->items.size() == 1 && hl->items[0] == U" ");
    }
    step(env.click(*env.gui.top(), "IDC_NEW_CAMPAIGN_BUTTON"));
    CHECK(fe.top() == "IDD_CAMPAIGN_SELECTION_DIALOG");
    GuiDialog* cs = env.gui.top();
    CHECK(cs->get("IDC_CAMPAIGNS_LIST")->items.size() == 1 && cs->get("IDC_CAMPAIGNS_LIST")->selected == 0);
    CHECK(cs->get("IDC_PLAY_FACTION_A_BUTTON")->text == U"Rebel" && cs->get("IDC_STATIC_DIFFICULTY_NAME")->text == U"Normal");
    acts.clear();
    step(env.click(*cs, "IDC_PLAY_FACTION_B_BUTTON"));
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::StartCampaign && acts[0].campaign == "Story_Empire" &&
          acts[0].faction == "Empire" && acts[0].difficulty == 1);
    // Esc on the selection goes back to the single player menu.
    step(env.frame({0, 0}, false, {vk::kEscape}));
    CHECK(fe.top() == "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG");

    // In game: pause menu -> save (select fills the edit) -> SaveGame; quit -> confirm -> QuitToMainMenu.
    env.gui.close_all();
    fe.show_pause_menu();
    CHECK(fe.pause_menu_open() && env.gui.has_focus());
    {  // #1095: retail keeps the shipped layout's empty row between Options and Quit Game (GUIDialogs.rc [H], capture [M]).
        const GuiDialog& pm = *env.gui.top();
        const auto top_of = [&](const char* id) { return pm.control_rect(static_cast<size_t>(pm.find(id))).max.y; };
        const float step_y = top_of("IDC_LOAD_GAME") - top_of("IDC_INGAME_OPTIONS");
        CHECK(step_y == 43.0f && top_of("IDC_INGAME_OPTIONS") - top_of("IDC_GAME_OPTIONS_QUIT") == 2.0f * step_y &&
              top_of("IDC_GAME_OPTIONS_QUIT") - top_of("IDC_GAME_OPTIONS_RESUME") == step_y);
        const GuiRect pr = pm.rect();
        CHECK(pr.height() == 328.0f && std::fabs(pr.max.y + pr.min.y) <= 1.0f);
        CHECK(pr.contains(pm.control_rect(static_cast<size_t>(pm.find("IDC_GAME_OPTIONS_RESUME"))).min));
        // The moved button still takes its click.
        const GuiRect quit = pm.control_rect(static_cast<size_t>(pm.find("IDC_GAME_OPTIONS_QUIT")));
        CHECK(pm.control_at({0.5f * (quit.min.x + quit.max.x), 0.5f * (quit.min.y + quit.max.y)}) == pm.find("IDC_GAME_OPTIONS_QUIT"));
    }
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    GuiDialog* sv = env.gui.top();
    CHECK(fe.top() == "IDD_SAVE_GAME_DIALOG" && sv->get("IDC_SAVE_GAME_LIST")->items.size() == 2);
    {
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::SelectionChanged;
        e[0].dialog = "IDD_SAVE_GAME_DIALOG";
        e[0].control = "IDC_SAVE_GAME_LIST";
        e[0].value = 1;
        step(e);
        CHECK(sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"save_b");  // N1 / t09: the save's name, not its label
    }
    acts.clear();
    step(env.click(*sv, "IDC_SAVE_GAME_BUTTON"));
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::SaveGame && acts[0].save == "save_b");
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG");
    // N1 / t09: Save on an existing name asks first (No keeps the Save dialog, Yes saves and closes it), Delete asks, the
    // host re-lists with refresh_saves(), and a blocked save disables Save and shows the reason in the name field.
    exists = true;
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    sv = env.gui.top();
    CHECK(fe.top() == "IDD_SAVE_GAME_DIALOG" && sv->get("IDC_SAVE_GAME_BUTTON")->enabled && sv->get("IDC_SAVE_GAME_NAME_EDIT")->text.empty());
    sv->set_text("IDC_SAVE_GAME_NAME_EDIT", U"save_a");
    acts.clear();
    step(env.click(*sv, "IDC_SAVE_GAME_BUTTON"));
    CHECK(acts.empty() && fe.top() == "IDD_DIALOG_BOX_QUIT_CONFIRM");
    CHECK(env.gui.top()->get("IDC_CAPTION")->text == U"Overwrite Save Game?" && env.gui.top()->get("IDC_USER_TEXT_STRING_1")->visible &&
          env.gui.top()->get("IDC_USER_TEXT_STRING_1")->text == U"save_a");
    step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_RIGHT"));
    CHECK(acts.empty() && fe.top() == "IDD_SAVE_GAME_DIALOG");
    step(env.click(*sv, "IDC_SAVE_GAME_BUTTON"));
    step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_LEFT"));
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::SaveGame && acts[0].save == "save_a" && fe.top() == "IDD_GAME_OPTIONS_DIALOG");
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    sv = env.gui.top();
    sv->set_selected("IDC_SAVE_GAME_LIST", 0);
    acts.clear();
    step(env.click(*sv, "IDC_DELETE_GAME_BUTTON"));
    CHECK(acts.empty() && fe.top() == "IDD_DIALOG_BOX_QUIT_CONFIRM" && env.gui.top()->get("IDC_CAPTION")->text == U"Delete saved game?");
    step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_LEFT"));
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::DeleteSave && acts[0].save == "save_a" && fe.top() == "IDD_SAVE_GAME_DIALOG");
    saves.erase(saves.begin());
    fe.refresh_saves();
    CHECK(sv->get("IDC_SAVE_GAME_LIST")->items.size() == 1);
    step(env.click(*sv, "IDC_SAVE_CANCEL_BUTTON"));
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG");
    blocker = U"a battle is running";
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    sv = env.gui.top();
    CHECK(!sv->get("IDC_SAVE_GAME_BUTTON")->enabled && !sv->get("IDC_SAVE_GAME_NAME_EDIT")->enabled &&
          sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"a battle is running");
    acts.clear();
    {
        std::vector<GuiEvent> e(1);  // Enter in the (disabled) name field
        e[0].kind = GuiEvent::Kind::Submitted;
        e[0].dialog = "IDD_SAVE_GAME_DIALOG";
        e[0].control = "IDC_SAVE_GAME_NAME_EDIT";
        step(e);
    }
    step(env.click(*sv, "IDC_SAVE_GAME_BUTTON"));
    CHECK(acts.empty() && fe.top() == "IDD_SAVE_GAME_DIALOG");
    step(env.click(*sv, "IDC_SAVE_CANCEL_BUTTON"));
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG");
    blocker.clear();
    exists = false;
    {
        // [port: Gabriel] the saved games tree: campaign > faction > playthrough, newest first; the newest save's groups
        // open; a click on a group row opens / closes it (closing closes the groups inside it); Load on a group toggles it.
        auto lvl = [](const char* key, const char32_t* label, const char* icon = "") { return SaveGroupLevel{key, label, icon}; };
        saves = {
            {"new", U"new  -  Week 9", "i_icon_empire.tga", {lvl("c:GCW", U"Galactic Civil War"), lvl("Empire", U"Empire", "i_icon_empire.tga"), lvl("p2", U"Game 2")}},
            {"rebel", U"rebel  -  Week 2", "i_icon_rebel.tga", {lvl("c:GCW", U"Galactic Civil War"), lvl("Rebel", U"Rebel", "i_icon_rebel.tga"), lvl("p3", U"Game 3")}},
            {"old", U"old  -  Week 4", "i_icon_empire.tga", {lvl("c:GCW", U"Galactic Civil War"), lvl("Empire", U"Empire", "i_icon_empire.tga"), lvl("p1", U"Game 1")}},
            {"older", U"older  -  Week 3", "i_icon_empire.tga", {lvl("c:GCW", U"Galactic Civil War"), lvl("Empire", U"Empire", "i_icon_empire.tga"), lvl("p2", U"Game 2")}},
            {"bad", U"bad  -  (unreadable)"},
        };
        step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
        sv = env.gui.top();
        const GuiControl* l = sv->get("IDC_SAVE_GAME_LIST");
        const std::vector<std::u32string> open_rows = {U"[-] Galactic Civil War  (4)", U"[-] Empire  (3)", U"[-] Game 2  (2)",
                                                      U"new  -  Week 9", U"older  -  Week 3", U"[+] Game 1  (1)",
                                                      U"[+] Rebel  (1)", U"bad  -  (unreadable)"};
        CHECK(l->items == open_rows);
        CHECK((l->item_indent == std::vector<uint8_t>{0, 1, 2, 3, 3, 2, 1, 0}));
        CHECK(l->item_icons.size() == 8 && l->item_icons[1] == "i_icon_empire.tga" && l->item_icons[3] == "i_icon_empire.tga" &&
              l->item_icons[0].empty() && l->item_icons[7].empty());
        auto row_event = [&](GuiEvent::Kind k, int32_t row) {
            std::vector<GuiEvent> e(1);
            e[0].kind = k;
            e[0].dialog = "IDD_SAVE_GAME_DIALOG";
            e[0].control = "IDC_SAVE_GAME_LIST";
            e[0].value = row;
            step(e);
        };
        row_event(GuiEvent::Kind::SelectionChanged, 4);  // a save row: its name into the edit
        CHECK(sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"older");
        row_event(GuiEvent::Kind::SelectionChanged, 6);  // a group row: the edit keeps the name
        row_event(GuiEvent::Kind::RowClicked, 6);
        CHECK(sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"older" && l->items.size() == 9 && l->items[6] == U"[-] Rebel  (1)" &&
              l->items[7] == U"[+] Game 3  (1)" && l->item_indent[7] == 2 && l->selected == 6);
        row_event(GuiEvent::Kind::RowClicked, 0);  // closing the campaign closes everything inside it
        CHECK(l->items.size() == 2 && l->items[0] == U"[+] Galactic Civil War  (4)");
        row_event(GuiEvent::Kind::RowClicked, 0);  // ... and opening it shows its factions closed
        CHECK(l->items.size() == 4 && l->items[1] == U"[+] Empire  (3)" && l->items[2] == U"[+] Rebel  (1)");
        step(env.click(*sv, "IDC_SAVE_CANCEL_BUTTON"));
        step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));  // reopened: the newest save's groups open again
        sv = env.gui.top();
        l = sv->get("IDC_SAVE_GAME_LIST");
        CHECK(fe.top() == "IDD_SAVE_GAME_DIALOG" && l->items.size() == 8 && l->items[2] == U"[-] Game 2  (2)");
        sv->set_selected("IDC_SAVE_GAME_LIST", 2);
        acts.clear();
        step(env.click(*sv, "IDC_DELETE_GAME_BUTTON"));  // Delete on a group row: nothing
        CHECK(acts.empty() && fe.top() == "IDD_SAVE_GAME_DIALOG");
        sv->set_selected("IDC_SAVE_GAME_LIST", 4);
        step(env.click(*sv, "IDC_DELETE_GAME_BUTTON"));  // ... on a save row: that save
        CHECK(fe.top() == "IDD_DIALOG_BOX_QUIT_CONFIRM" && env.gui.top()->get("IDC_USER_TEXT_STRING_1")->text == U"older");
        step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_RIGHT"));
        CHECK(acts.empty() && fe.top() == "IDD_SAVE_GAME_DIALOG");
        step(env.click(*sv, "IDC_SAVE_CANCEL_BUTTON"));
        CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG");
    }
    // #1095 (retail capture [M], TEXT_QUIT_SURE [H]): Quit Game asks "Quit Current Game?" with the Esc menu hidden; No and
    // Esc bring the menu back; the menu still counts as open (the game stays paused).
    const auto quit_box = [&] {
        step(env.click(*env.gui.top(), "IDC_GAME_OPTIONS_QUIT"));
        CHECK(fe.top() == "IDD_DIALOG_BOX_QUIT_CONFIRM" && env.gui.top()->get("IDC_DIALOG_BOX_BUTTON_LEFT")->text == U"Yes");
        CHECK(env.gui.top()->get("IDC_CAPTION")->text == U"Quit Current Game?");
        CHECK(!env.gui.find("IDD_GAME_OPTIONS_DIALOG") && fe.pause_menu_open());
    };
    quit_box();
    step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_RIGHT"));
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG" && acts.empty() && fe.pause_menu_open());
    quit_box();
    step(env.frame({0, 0}, false, {vk::kEscape}));
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG" && acts.empty());
    quit_box();
    acts.clear();
    step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_LEFT"));
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::QuitToMainMenu);
    CHECK(!fe.pause_menu_open());
    fe.show_pause_menu();
    // Resume with Esc.
    acts.clear();
    step(env.frame({0, 0}, false, {vk::kEscape}));
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::ResumeGame && !fe.pause_menu_open());

    // Audio options: sliders from the provider, live preview, Cancel reverts.
    GuiDialog* au = env.gui.open("IDD_AUDIO_OPTIONS_DIALOG");
    (void)au;
    env.gui.close("IDD_AUDIO_OPTIONS_DIALOG");
    fe.show_pause_menu();
    {
        // Open audio as the menus do (IDD_IN_GAME_OPTIONS_DIALOG is not in the test script: push through a click event).
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::Clicked;
        e[0].dialog = "IDD_IN_GAME_OPTIONS_DIALOG";
        e[0].control = "IDC_IN_GAME_OPTIONS_AUDIO";
        step(e);
    }
    au = env.gui.top();
    CHECK(fe.top() == "IDD_AUDIO_OPTIONS_DIALOG" && au->get("IDC_SLIDER_MASTER_VOLUME")->value == 50 &&
          au->get("IDC_SLIDER_MUSIC_VOLUME")->value == 25);
    acts.clear();
    {
        const GuiRect r = au->control_rect(static_cast<size_t>(au->find("IDC_SLIDER_MASTER_VOLUME")));
        const Vec2f end = env.gui.canvas().canvas_to_pixel(r.max.x - 0.5f, 0.5f * (r.min.y + r.max.y));
        step(env.frame(end, true));
        step(env.frame(end, false));
    }
    CHECK(!acts.empty() && acts.back().kind == MenuAction::Kind::PreviewAudio && acts.back().audio.master == 1.0f);
    // #62 t01 (0x81c20, dialog event 5 [H]): releasing the SFX slider asks for the SFX test, the dialog slider for the speech
    // test; the master (and music) slider has none.
    {
        auto count = [&](MenuAction::Kind k) {
            int n = 0;
            for (const MenuAction& a : acts) n += a.kind == k ? 1 : 0;
            return n;
        };
        using K = MenuAction::Kind;
        CHECK(count(K::TestAudioSfx) == 0 && count(K::TestAudioSpeech) == 0);  // the master slider's release
        const struct {
            const char* slider;
            int sfx, speech;
        } cases[] = {{"IDC_SLIDER_SOUND_EFFECTS_VOLUME", 1, 0}, {"IDC_SLIDER_DIALOG_VOLUME", 0, 1}};
        for (const auto& c : cases) {
            const auto si = static_cast<size_t>(au->find(c.slider));
            const GuiRect r = au->control_rect(si);
            // #576: a press on the track (here its far end from the thumb) moves the value but sends no release, so no test.
            acts.clear();
            const GuiRect th = env.gui.slider_thumb(*au, si);
            const bool thumb_left = 0.5f * (th.min.x + th.max.x) < 0.5f * (r.min.x + r.max.x);
            const Vec2f track = env.gui.canvas().canvas_to_pixel(thumb_left ? r.max.x - 1.0f : r.min.x + 1.0f, 0.5f * (r.min.y + r.max.y));
            CHECK(!th.contains(env.gui.canvas().pixel_to_canvas(track.x, track.y)));
            step(env.frame(track, true));
            step(env.frame(track, false));
            CHECK(count(K::TestAudioSfx) == 0 && count(K::TestAudioSpeech) == 0);
            CHECK(count(K::PreviewAudio) > 0);  // the value moved
            // A press on the thumb, dragged and released: one release, the test sound.
            acts.clear();
            const GuiRect t2 = env.gui.slider_thumb(*au, si);
            const Vec2f on = env.gui.canvas().canvas_to_pixel(0.5f * (t2.min.x + t2.max.x), 0.5f * (t2.min.y + t2.max.y));
            const Vec2f mid = env.gui.canvas().canvas_to_pixel(0.5f * (r.min.x + r.max.x), 0.5f * (r.min.y + r.max.y));
            step(env.frame(on, true));
            step(env.frame(mid, true));
            CHECK(count(K::TestAudioSfx) == 0 && count(K::TestAudioSpeech) == 0);  // the press and the drag only preview
            step(env.frame(mid, false));
            CHECK(count(K::TestAudioSfx) == c.sfx && count(K::TestAudioSpeech) == c.speech);
        }
    }
    acts.clear();
    step(env.click(*au, "IDC_OK"));  // closing stops the speech stream (0x81bd0)
    CHECK(acts.size() == 2 && acts[0].kind == MenuAction::Kind::ApplyAudio && acts[0].audio.master == 1.0f &&
          acts[0].audio.music == 0.25f && acts[1].kind == MenuAction::Kind::StopAudioTest);

    // Keyboard: the focused key-capture edit takes the next key; Accept writes the table and syncs Bindings.
    {
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::Clicked;
        e[0].dialog = "IDD_IN_GAME_OPTIONS_DIALOG";
        e[0].control = "IDC_IN_GAME_OPTIONS_KEYBOARD";
        step(e);
    }
    GuiDialog* kb = env.gui.top();
    CHECK(fe.top() == "IDD_KEYBOARD_OPTIONS_DIALOG" && kb->get("IDC_EDIT_STOP")->text == U"H" &&
          kb->get("IDC_EDIT_GROUP_1_SELECT")->text == U"1");
    step(env.click(*kb, "IDC_EDIT_STOP"));
    step(env.frame({0, 0}, false, {vk::key('j')}));  // a free key: taken at once
    CHECK(kb->get("IDC_EDIT_STOP")->text == U"J" && keys.binding(hk::kStop).key == 'H');  // not applied yet
    step(env.frame({0, 0}, false, {vk::kControl, vk::key('q')}));  // Ctrl+Q is select like's key: UI5 t09 asks first
    CHECK(fe.top() == "IDD_DIALOG_BOX_QUIT_CONFIRM" && kb->get("IDC_EDIT_STOP")->text == U"J");
    {
        GuiDialog* qb = env.gui.top();
        CHECK(qb->get("IDC_USER_TEXT_STRING_1")->text == U"Ctrl + Q is already assigned to the game command Select Like." &&
              qb->get("IDC_USER_TEXT_STRING_1")->visible);
        CHECK(qb->get("IDC_USER_TEXT_STRING_2")->text == U"Do you want to re-assign Ctrl + Q to game command Stop?");
        step(env.click(*qb, "IDC_DIALOG_BOX_BUTTON_LEFT"));  // OK: the key moves here
    }
    CHECK(fe.top() == "IDD_KEYBOARD_OPTIONS_DIALOG" && kb->get("IDC_EDIT_STOP")->text == U"Ctrl + Q");
    acts.clear();
    step(env.click(*kb, "IDC_APPLY"));
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::KeybindingsChanged);
    CHECK(keys.binding(hk::kStop).key == 'Q' && keys.binding(hk::kStop).mod == HotkeyMod::Ctrl &&
          keys.binding(hk::kSelectLike).key == -1);
    CHECK(binds.binding(Action::Stop, 0).key == 'Q' && binds.binding(Action::Stop, 0).mods == kModCtrl);
    CHECK(keyboard_edit_slot("IDC_EDIT_GROUP_0_SELECT") == 9 && keyboard_edit_slot("IDC_EDIT_GROUP_1_SELECT") == 0 &&
          keyboard_edit_slot("IDC_EDIT_SCROLL_UP") == hk::kScrollUp && keyboard_edit_slot("IDC_EDIT_IP") == -1);
    // #45 t08 (the retail key-label builder FUN_1400aa720 [M]): the TEXT_KEY_* names; without a table, retail's English.
    CHECK(hotkey_label({0x7B, HotkeyMod::None}) == U"F12" && hotkey_label({0x6D, HotkeyMod::None}) == U"Subtract" &&
          hotkey_label({'1', HotkeyMod::Shift}) == U"Shift + 1" && hotkey_label({0x65, HotkeyMod::Ctrl}) == U"Ctrl + Numpad 5");
    CHECK(hotkey_label({-1, HotkeyMod::None}) == U"Not Set!" && hotkey_label({0x91, HotkeyMod::None}) == U"Scrlk" &&
          hotkey_label({0x90, HotkeyMod::None}) == U"Numlock" && hotkey_label({0x14, HotkeyMod::Alt}) == U"Alt + Caps Lock");
    CHECK(hotkey_label({0x13, HotkeyMod::None}) == U"Pause" && hotkey_label({0x1B, HotkeyMod::None}) == U"Esc" &&
          hotkey_label({0x07, HotkeyMod::None}) == U"Key 7" && hotkey_label({0xDC, HotkeyMod::None}) == U"\\");  // [port]
    {
        TextDatabase de;  // a German table
        de.add("TEXT_KEY_PAGE_UP", u"Bild auf");
        de.add("TEXT_KEY_SHIFT_MODIFIER", u"Umschalt + ");
        de.add("TEXT_KEY_UNDEFINED", u"Nicht belegt!");
        de.add("TEXT_KEY_F12", u"F12");
        CHECK(hotkey_label({0x21, HotkeyMod::Shift}, &de) == U"Umschalt + Bild auf" && hotkey_label({-1, HotkeyMod::None}, &de) == U"Nicht belegt!");
        CHECK(hotkey_label({0x22, HotkeyMod::None}, &de) == U"Page Down");  // not in this table: the English stand-in
        CHECK(hotkey_label({0x7B, HotkeyMod::None}, &de) == U"F12" && hotkey_label({'Q', HotkeyMod::None}, &de) == U"Q");
    }

    // UI5 t09 (legacy docs/re/UI.md §4.3 Capture): Delete / Backspace bind like any key, Tab is a key (focus stays), a conflict can be
    // refused (Cancel), Back closes without applying or asking, Esc on a field in capture restores its applied key.
    CHECK(std::string_view(hotkey_action_text_id(hk::kSelectLike)) == "TEXT_SELECT_LIKE" &&
          std::string_view(hotkey_action_text_id(130)) == "TEXT_GROUP_8_SELECT" && hotkey_action_text_id(160) == nullptr);
    CHECK(hotkey_action_label(hk::kSelectLike) == U"Select Like" &&
          hotkey_action_label(static_cast<uint16_t>(hotkey_slot("Ability_SpreadOut"))) == U"Spread Out" &&
          hotkey_action_label(static_cast<uint16_t>(hotkey_slot("Taunt1"))) == U"Taunt 1");
    {
        HotkeyTable t;
        const auto holo = static_cast<uint16_t>(hotkey_slot("MissionHolocron"));
        CHECK(t.conflicts(hk::kStop, {vk::kTab, HotkeyMod::None}) == std::vector<uint16_t>{holo});
        CHECK(t.conflicts(hk::kStop, {'J', HotkeyMod::None}).empty() && t.conflicts(hk::kStop, HotkeyBinding{}).empty());
        CHECK(t.conflicts(0, {'2', HotkeyMod::None}).size() == 4);  // group 2's recall key and its three derived keys
    }
    auto open_keys = [&] {
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::Clicked;
        e[0].dialog = "IDD_IN_GAME_OPTIONS_DIALOG";
        e[0].control = "IDC_IN_GAME_OPTIONS_KEYBOARD";
        step(e);
        GuiDialog* k = env.gui.top();
        step(env.click(*k, "IDC_EDIT_STOP"));
        return k;
    };
    kb = open_keys();
    CHECK(fe.top() == "IDD_KEYBOARD_OPTIONS_DIALOG" && kb->get("IDC_EDIT_STOP")->text == U"Ctrl + Q");
    step(env.frame({0, 0}, false, {vk::kDelete}));  // a key like any other
    CHECK(kb->get("IDC_EDIT_STOP")->text == U"Delete" && keys.binding(hk::kStop).key == 'Q');
    step(env.frame({0, 0}, false, {vk::kTab}));  // Tab: MissionHolocron's key -> asks; focus stays on the field
    CHECK(fe.top() == "IDD_DIALOG_BOX_QUIT_CONFIRM" && env.gui.top()->get("IDC_DIALOG_BOX_BUTTON_RIGHT")->text == U"Cancel");
    step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_RIGHT"));  // Cancel: nothing changes
    CHECK(fe.top() == "IDD_KEYBOARD_OPTIONS_DIALOG" && kb->get("IDC_EDIT_STOP")->text == U"Delete" &&
          kb->focus_index() == kb->find("IDC_EDIT_STOP"));
    step(env.frame({0, 0}, false, {vk::kEscape}));  // Esc on the field in capture: back to the applied key, focus gone
    CHECK(fe.top() == "IDD_KEYBOARD_OPTIONS_DIALOG" && kb->get("IDC_EDIT_STOP")->text == U"Ctrl + Q" && kb->focus_index() < 0);
    step(env.click(*kb, "IDC_EDIT_STOP"));
    step(env.frame({0, 0}, false, {vk::kBack}));
    CHECK(kb->get("IDC_EDIT_STOP")->text == U"Backspace");
    acts.clear();
    step(env.click(*kb, "IDC_OK"));  // Back with an unapplied edit: closes, nothing applied, no question
    CHECK(fe.top() != "IDD_KEYBOARD_OPTIONS_DIALOG" && fe.top() != "IDD_DIALOG_BOX_QUIT_CONFIRM" && acts.empty() &&
          keys.binding(hk::kStop).key == 'Q');
    kb = open_keys();
    CHECK(kb->get("IDC_EDIT_STOP")->text == U"Ctrl + Q");  // the dropped edit is gone
    // Esc with no field in capture closes the page the same way.
    step(env.frame({0, 0}, false, {vk::kEscape}));
    step(env.frame({0, 0}, false, {vk::kEscape}));
    CHECK(fe.top() != "IDD_KEYBOARD_OPTIONS_DIALOG" && fe.top() != "IDD_DIALOG_BOX_QUIT_CONFIRM" && acts.empty());
    // Esc in the tutorial list goes where its Cancel goes (the main menu, which opened it).
    {
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::Cancel;
        e[0].dialog = "IDD_SELECT_TUTORIAL_DIALOG";
        step(e);
        CHECK(fe.top() == "IDD_MAIN_MENU_DIALOG");
    }
}

// #1782: the solo bar at 1080p fits fifty 17-pixel tiles between its two caps.
void check_loading_bar(Env& env, const GuiDialog& d, int lit) {
    const GuiRect r = d.control_rect(static_cast<size_t>(d.find("IDC_PROGRESS_SOLO")));
    HudDrawList dl;
    env.gui.build(dl, env.now);
    int caps = 0, tiles = 0;
    float x = r.min.x + 2.0f * d.stretch_x();
    for (uint32_t l = 0; l < kHudLayers; ++l) {
        for (const HudQuad& q : dl.items(l, HudList::Alpha)) {
            if (q.uv0.y != 96.0f / 256.0f) continue;
            CHECK(q.max.y == r.max.y && q.min.y == r.max.y - 15.0f);
            if (q.uv0.x < 4.0f / 256.0f) {
                ++caps;
                CHECK(std::fabs(q.max.x - q.min.x - 2.0f * d.stretch_x()) < 0.001f);
            } else {
                CHECK(std::fabs(q.min.x - x) < 0.001f);
                x = q.max.x;
                CHECK(q.uv0.x == (tiles < lit ? 21.0f : 4.0f) / 256.0f);
                ++tiles;
            }
        }
    }
    CHECK(caps == 2 && tiles == 50);
    CHECK(std::fabs(x - (r.max.x - 2.0f * d.stretch_x())) < 0.001f);
}

void test_load_screen() {
    Env env;
    env.gui.resize(1920, 1080);
    LoadScreen ls;
    LoadScreenInfo info;
    info.planet_name = U"Kuat";
    info.history = {U"line 1", U"line 2"};
    info.planet_icon = "i_planet_kuat.tga";
    info.map_icon = "_space_planet_kuat.dds";
    float progress = 0.0f;
    ls.set_progress_source([&] { return progress; });
    CHECK(ls.open(env.gui, LoadScreenKind::Skirmish, info));
    GuiDialog* d = env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
    CHECK(d && !d->get("IDC_BEGIN_BUTTON")->visible && d->get("IDC_STATIC_PLANET_NAME")->text == U"Kuat");
    // #1489 (0x8f6c0): the map preview keeps its Small_Frame border (retail's light frame round it); other images do not.
    CHECK(d && d->get("IDC_MAP_ICON")->visible && d->get("IDC_MAP_ICON")->image_frame && !d->get("IDC_PLANET_ICON")->image_frame);
    if (d) {  // drawn: the image, then the border pieces round the same rectangle
        HudDrawList dl;
        env.gui.build(dl, 0.0);
        const GuiRect mr = d->control_rect(static_cast<size_t>(d->find("IDC_MAP_ICON")));
        size_t edge = 0;
        for (uint32_t l = 0; l < kHudLayers; ++l)
            for (const HudQuad& q : dl.items(l, HudList::Alpha))
                if (std::abs(q.min.x - mr.min.x) < 0.01f && q.max.x < mr.min.x + 8.0f && q.min.y >= mr.min.y - 0.01f && q.max.y <= mr.max.y + 0.01f)
                    ++edge;  // a left-edge piece (Small_Frame_Left / corners)
        CHECK(edge > 0);
    }
    // no live scene around it, the planet's text in the list, the overlay by default, no asset name as the title.
    CHECK(d && d->options().opaque_backdrop && d->get("IDC_LIST_REFERENCE")->items.size() >= 2 &&
          d->get("IDC_LIST_REFERENCE")->items[0] == U"line 1");
    CHECK(gui_no_asset_name(U"_Space_Planet_Felucia_01.ted").empty() && gui_no_asset_name(U"Data\\Art\\x").empty() &&
          gui_no_asset_name(U"Kuat") == U"Kuat" && gui_no_asset_name(U"Mk. II") == U"Mk. II");
    // QA U2: wrap first, then "..."; full-screen art is only the 1024 x 768 kind.
    {
        const int32_t f = env.fonts.font("Arial", 8.0f, 768);
        const std::u32string name = U"Skipray Blastboat Squadron Commander Extra Long x12";
        const auto w = static_cast<float>(env.fonts.measure(f, U"Skipray Blastboat"));
        const std::vector<std::u32string> two = fit_text_lines(env.fonts, f, name, w, 2);
        CHECK(two.size() == 2 && two[0] == U"Skipray Blastboat" && two[1].size() > 3 && two[1].ends_with(U"...") &&
              static_cast<float>(env.fonts.measure(f, two[1])) <= w);
        const std::vector<std::u32string> fits = fit_text_lines(env.fonts, f, U"TIE x7", 1000.0f, 2);
        CHECK(fits.size() == 1 && fits[0] == U"TIE x7");
        GuiImage art;
        art.valid = true;
        art.size = {1024.0f, 768.0f};
        CHECK(gui_full_screen_art(art));
        art.size = {512.0f, 1024.0f};
        CHECK(!gui_full_screen_art(art));
        // #1489 / #1491: Thrawn's Revenge's 3840 x 2160 loadmenuback / battle_summary are full-screen art too (they were
        // drawn inside the dialog with the 2-unit frame pieces round it: the thin border); a panel tile is not.
        art.size = {3840.0f, 2160.0f};
        CHECK(gui_full_screen_art(art));
        art.size = {1024.0f, 512.0f};
        CHECK(!gui_full_screen_art(art));
        if (d) {  // the base area, stretched with the dialog
            const GuiRect ar = full_screen_art_rect(*d);
            CHECK(std::abs(ar.width() - kHudBaseWidth * d->stretch_x()) < 0.01f && std::abs(ar.height() - kHudBaseHeight) < 0.01f &&
                  std::abs(ar.min.x + ar.max.x) < 0.01f && std::abs(ar.min.y + ar.max.y) < 0.01f);
        }
    }
    CHECK(d && !d->get("IDC_PROGRESS0")->visible && !d->get("IDC_PROGRESS1")->visible && !d->get("IDC_PLAYER_NAME_0")->visible &&
          !d->get("IDC_PLAYER_NAME_1")->visible && d->get("IDC_PROGRESS_SOLO")->visible && d->get("IDC_PLANET_ICON")->image == "i_planet_kuat.tga");
    std::vector<LoadScreenEvent> out;
    check_loading_bar(env, *d, 0);
    progress = 0.45f;
    ls.update({}, out);
    CHECK(out.empty() && ls.loading() && d->get("IDC_PROGRESS_SOLO")->value == 45);
    check_loading_bar(env, *d, 23);
    // While loading, a click where Begin will be does nothing.
    auto ev = env.click(*d, "IDC_BEGIN_BUTTON");
    ls.update(ev, out);
    CHECK(out.empty());
    env.sfx.clear();
    progress = 1.0f;
    ls.update({}, out);
    CHECK(out.size() == 1 && out[0].kind == LoadScreenEvent::Kind::Ready && ls.ready());
    check_loading_bar(env, *d, 50);
    CHECK(d->get("IDC_BEGIN_BUTTON")->visible && d->focus_index() == d->find("IDC_BEGIN_BUTTON"));
    CHECK(env.sfx.size() == 1 && env.sfx[0] == kLoadScreenReadySfx);
    out.clear();
    ev = env.frame({0, 0}, false, {vk::kReturn});  // Enter on the focused Begin button
    ls.update(ev, out);
    CHECK(out.size() == 1 && out[0].kind == LoadScreenEvent::Kind::Begin && !ls.is_open() &&
          env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG") == nullptr);
    // Without a Begin button the dialog closes with Begin as soon as loading completes.
    info.begin_button = false;
    CHECK(ls.open(env.gui, LoadScreenKind::Skirmish, info));
    out.clear();
    ls.update({}, out);
    CHECK(out.size() == 2 && out[0].kind == LoadScreenEvent::Kind::Ready && out[1].kind == LoadScreenEvent::Kind::Begin &&
          !ls.is_open());
    CHECK(std::string(load_screen_dialog(LoadScreenKind::SpaceMission)) == "IDD_SPACE_MISSION_LOAD_DIALOG");
    CHECK(load_screen_weather_icon("i_pa_weather_rain.tga") == "load_weather_rain.tga" &&
          load_screen_weather_icon("i_pr_supports_bank.tga") == "i_pr_supports_bank.tga" && load_screen_weather_icon("").empty());  // #2176
    // #138, legacy docs/re/UI.md §5.1 "Which dialog": a SET_TACTICAL_MAP override, a LINK_TACTICAL battle (0x28f590 ->
    // 0x8dc40) take the Mission pair; without a map name, and any other battle, the Battle pair.
    CHECK(mission_load_screen(true, false, "_Land_Planet_Kessel_01.ted") && mission_load_screen(false, true, "Kessel.ted"));
    CHECK(!mission_load_screen(true, true, "") && !mission_load_screen(false, false, "_Land_Planet_Kessel_01.ted"));
    CHECK(mission_text_id("MT", "_Story_Space.ted") == "MT_STORY_SPACE" && mission_text_id("MB", "Data\\Art\\Maps\\A.TED") == "MBA");
    {  // 0x8f6c0: the Mission pair shows the planet's name, the mission's title and briefing, and the map
        LoadScreenInfo mission;
        mission.planet_name = U"Hoth";
        mission.mission_title = U"Echo Base";
        mission.mission_brief = {U"Hold the generator."};
        mission.map_icon = "_story_space.dds";
        CHECK(ls.open(env.gui, LoadScreenKind::SpaceMission, mission));
        const GuiDialog* m = env.gui.find("IDD_SPACE_MISSION_LOAD_DIALOG");
        CHECK(m && m->get("IDC_STATIC_PLANET_NAME")->text == U"Hoth" && m->get("IDC_MISSION_STATIC")->text == U"Echo Base" && m->get("IDC_MISSION_STATIC")->tint_text &&
              m->get("IDC_MISSION_LIST")->items == std::vector<std::u32string>{U"Hold the generator."} &&
              m->get("IDC_MAP_ICON")->image == "_story_space.dds" && m->get("IDC_MAP_ICON")->visible);
        ls.close();
    }
    CHECK(battle_load_screen(true, false, false) == LoadScreenKind::LandMission);
    CHECK(battle_load_screen(true, false, true) == LoadScreenKind::SpaceMission);
    CHECK(battle_load_screen(true, true, true) == LoadScreenKind::SpaceMission);
    CHECK(battle_load_screen(false, true, false) == LoadScreenKind::Skirmish && battle_load_screen(false, true, true) == LoadScreenKind::Skirmish);
    CHECK(battle_load_screen(false, false, false) == LoadScreenKind::LandBattle);
    CHECK(battle_load_screen(false, false, true) == LoadScreenKind::SpaceBattle);
    // #138: the ##N inserts (ui::replace_all): every copy, left to right; an inserted value holding the tag stays as is.
    CHECK(replace_all(U"##0 and ##0, ##1", U"##0", U"A") == U"A and A, ##1");
    CHECK(replace_all(U"##0!", U"##0", U"x##0") == U"x##0!" && replace_all(U"abc", U"", U"z") == U"abc");
    LoadScreenInfo raw;
    raw.planet_name = U"_Space_Planet_Felucia_01.ted";
    CHECK(ls.open(env.gui, LoadScreenKind::Skirmish, raw));
    d = env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
    CHECK(d && d->get("IDC_STATIC_PLANET_NAME")->text.empty());
    // #1040 (0x8f6c0 [H]): a battle's title is "%s %s" of TEXT_PREPARE_FOR_LAND_BATTLE / _SPACE_BATTLE and the planet.
    LoadScreenInfo titled;
    titled.planet_name = U"Hoth";
    titled.title_prefix = U"Land Battle at";
    CHECK(ls.open(env.gui, LoadScreenKind::Skirmish, titled));
    d = env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
    CHECK(d && d->get("IDC_STATIC_PLANET_NAME")->text == U"Land Battle at Hoth");
    // #1149 (0x8f6c0 [H]): the title is white unless the host passes the planet owner's colour.
    CHECK(d && d->get("IDC_STATIC_PLANET_NAME")->tint == (Rgba8{255, 255, 255, 255}));
    titled.title_color = Rgba8{230, 30, 20, 255};
    CHECK(ls.open(env.gui, LoadScreenKind::Skirmish, titled));
    d = env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
    CHECK(d && d->get("IDC_STATIC_PLANET_NAME")->tint == (Rgba8{230, 30, 20, 255}));
    titled.planet_name = U"_Land_Planet_Hoth_01.ted";  // no displayable name: no title, not the prefix alone
    CHECK(ls.open(env.gui, LoadScreenKind::Skirmish, titled));
    d = env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
    CHECK(d && d->get("IDC_STATIC_PLANET_NAME")->text.empty());
    // 0x8f6c0 returns at once without a battle planet (TR's skirmish maps that name none): the rc's text and images stay.
    LoadScreenInfo nowhere;
    nowhere.place = false;
    nowhere.planet_name = U"Hoth";
    nowhere.planet_icon = "i_planet_hoth.tga";
    CHECK(ls.open(env.gui, LoadScreenKind::Skirmish, nowhere));
    d = env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
    CHECK(d && d->get("IDC_STATIC_PLANET_NAME")->text == U"current planet name" && d->get("IDC_PLANET_ICON")->image.empty() &&
          d->get("IDC_PROGRESS_SOLO")->visible && !d->get("IDC_PROGRESS0")->visible);
    ls.close();
    // #1104: Esc while the load screen reads "Loading..." used to reach FrontEnd::on_cancel, whose generic pop() closed the
    // load dialog: LoadScreen then lost it and never posted Begin, so the story never started (a frozen battle view). The
    // load dialogs have no cancel: Esc is ignored, and the screen carries on to Ready and Begin.
    {
        FrontEnd fe;
        fe.init(env.gui, CampaignMenu{}, {});
        LoadScreen esc;
        float p = 0.3f;
        esc.set_progress_source([&] { return p; });
        info.begin_button = true;  // single player: wait for Begin
        CHECK(esc.open(env.gui, LoadScreenKind::Skirmish, info));
        std::vector<MenuAction> acts;
        std::vector<LoadScreenEvent> evs;
        const auto esc_frame = env.frame({0, 0}, false, {vk::kEscape});  // the GUI turns Esc into the dialog's Cancel
        fe.update(esc_frame, InputFrame{}, acts);
        esc.update(esc_frame, evs);
        CHECK(esc.is_open() && env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG") != nullptr && evs.empty() && acts.empty());
        // Even if something else closes the dialog while loading, the screen reopens it and still ends with Begin.
        env.gui.close("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
        esc.update({}, evs);
        CHECK(esc.is_open() && env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG") != nullptr && evs.empty());
        p = 1.0f;
        esc.update({}, evs);
        CHECK(evs.size() == 1 && evs[0].kind == LoadScreenEvent::Kind::Ready);
        const GuiDialog* ld = env.gui.find("IDD_SKIRMISH_BATTLE_LOAD_DIALOG");
        CHECK(ld && ld->get("IDC_BEGIN_BUTTON")->visible);
        evs.clear();
        esc.update(env.frame({0, 0}, false, {vk::kReturn}), evs);
        CHECK(evs.size() == 1 && evs[0].kind == LoadScreenEvent::Kind::Begin && !esc.is_open());
    }
}

const char* kGalacticXml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="i_main_commandbar"><Model_Name>i_galactic_controls.alo</Model_Name><Type>Shell</Type>
    <Model_Offset_X>True</Model_Offset_X><Model_Offset_Y>True</Model_Offset_Y><Hidden>True</Hidden></CommandBarComponent>
  <CommandBarComponent Name="map_shell"><Model_Name>planetary_mode.alo</Model_Name><Type>Shell</Type><Hidden>True</Hidden>
    <Model_Offset_X>False</Model_Offset_X><Model_Offset_Y>False</Model_Offset_Y><Manual_Offset>True</Manual_Offset></CommandBarComponent>
  <CommandBarComponent Name="g_planet_name"><Type>TextButton</Type><Font_Name>EmpireAtWar-Bold</Font_Name>
    <Font_Point_Size>7</Font_Point_Size><Text_Outline>True</Text_Outline><No_Shell>True</No_Shell><Left_Justified>True</Left_Justified>
    <Offset>30 0</Offset></CommandBarComponent>
  <CommandBarComponent Name="b_filters0"><Type>Button</Type><Toggle>True</Toggle></CommandBarComponent>
  <CommandBarComponent Name="b_filters1"><Type>Button</Type><Toggle>True</Toggle></CommandBarComponent>
  <CommandBarComponent Name="b_filters2"><Type>Button</Type><Toggle>True</Toggle></CommandBarComponent>
  <CommandBarComponent Name="b_filters3"><Type>Button</Type><Toggle>True</Toggle></CommandBarComponent>
  <CommandBarComponent Name="g_ground_level"><Type>Bar</Type><Bar_Texture_Name>i_pip0.tga i_pip1.tga i_pip2.tga</Bar_Texture_Name>
    <No_Shell>True</No_Shell><Default_Offset>0 -20</Default_Offset></CommandBarComponent>
  <CommandBarComponent Name="g_weather"><Type>Button</Type><No_Shell>True</No_Shell><Color>255 255 255 255</Color><Offset>-20 -31</Offset></CommandBarComponent>
  <CommandBarComponent Name="g_planet_ability"><Type>Button</Type><No_Shell>True</No_Shell><Color>255 255 255 255</Color><Offset>0 -34</Offset></CommandBarComponent>
  <CommandBarComponent Name="g_build"><Type>Button</Type><Icon_Texture_Name>i_icon_build.tga</Icon_Texture_Name><No_Shell>True</No_Shell></CommandBarComponent>
  <CommandBarComponent Name="g_ground_level_pips"><Type>Button</Type><Icon_Alternate_Texture_Name>i_pip1.tga i_pip1.tga</Icon_Alternate_Texture_Name><No_Shell>True</No_Shell><Default_Offset>34 -26</Default_Offset></CommandBarComponent>
  <CommandBarComponent Name="g_space_level_pips"><Type>Button</Type><Icon_Alternate_Texture_Name>i_pip2.tga i_pip2.tga</Icon_Alternate_Texture_Name><No_Shell>True</No_Shell><Default_Offset>34 -13</Default_Offset></CommandBarComponent>
  <CommandBarComponent Name="Text_Land_Fleet"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>10</Font_Point_Size><Text_Offset2>0 -20</Text_Offset2></CommandBarComponent>
  <CommandBarComponent Name="g_corruption_icon"><Type>Button</Type><Icon_Texture_Name>i_icon_corrupted.tga</Icon_Texture_Name><No_Shell>True</No_Shell></CommandBarComponent>
  <CommandBarComponent Name="g_enemy_hero"><Type>Button</Type><Icon_ALternate_Texture_Name>i_icon_hero.tga i_icon_empire_hero.tga</Icon_ALternate_Texture_Name>
    <No_Shell>True</No_Shell></CommandBarComponent>
  <CommandBarComponent Name="g_corruption_text"><Type>TextButton</Type><No_Shell>True</No_Shell><Font_Name>EmpireAtWar-Medium</Font_Name>
    <Font_Point_Size>6</Font_Point_Size><Text_Color>255 242 0 255</Text_Color><Offset>30 15</Offset><Left_Justified>True</Left_Justified></CommandBarComponent>
  <CommandBarComponent Name="g_credit_bar"><Type>Bar</Type><Bar_Texture_Name>cb0.tga cb1.tga cb2.tga</Bar_Texture_Name><Max_Bar_Level>2</Max_Bar_Level>
    <No_Shell>True</No_Shell><Default_Offset>0 8</Default_Offset></CommandBarComponent>
  <CommandBarComponent Name="g_planet_value"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
    <Font_Point_Size>6</Font_Point_Size><Text_Color>255 255 255 180</Text_Color><No_Shell>True</No_Shell>
    <Left_Justified>True</Left_Justified><Offset>30 -11</Offset></CommandBarComponent>
  <CommandBarComponent Name="g_conflict"><Type>Button</Type><Icon_Texture_Name>i_icon_conflict.tga</Icon_Texture_Name>
    <No_Shell>True</No_Shell><Offset>30 -16</Offset></CommandBarComponent>
  <CommandBarComponent Name="g_planet_ring"><Type>Button</Type><Icon_Texture_Name>planet_ring.tga</Icon_Texture_Name>
    <No_Shell>True</No_Shell><Color>255 255 255 255</Color></CommandBarComponent>
  <CommandBarComponent Name="Text_Credits"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
    <Font_Point_Size>7</Font_Point_Size><Text_Color>255 212 33 255</Text_Color><Right_Justified>True</Right_Justified></CommandBarComponent>
  <CommandBarComponent Name="b_option_g"><Type>TextButton</Type><Icon_Texture_Name>i_button_options.tga</Icon_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="Text_Day_Counter"><Type>TextButton</Type><Font_Name>Arial bold</Font_Name><Font_Point_Size>8</Font_Point_Size></CommandBarComponent>
  <CommandBarComponent Name="balance_pip"><Type>TextButton</Type>
    <Icon_Alternate_Texture_Name>i_bar_fight_red.tga i_bar_fight_blue.tga</Icon_Alternate_Texture_Name>
    <Selected_Texture_Name>i_bar_fight_flash.tga i_bar_fight_flash.tga</Selected_Texture_Name><No_Shell>True</No_Shell>
    <Offset>6 0</Offset><Pixel_Align>True</Pixel_Align><Icon_Offset>3 -1</Icon_Offset></CommandBarComponent>
  <CommandBarComponent Name="Text_Day_Credits"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>7</Font_Point_Size></CommandBarComponent>
  <CommandBarComponent Name="Text_Tech_Level"><Type>TextButton</Type><Font_Name>Arial Bold</Font_Name><Font_Point_Size>8</Font_Point_Size></CommandBarComponent>
  <CommandBarComponent Name="radar_galactic"><Type>Button</Type><Size>175 175</Size></CommandBarComponent>
  <CommandBarComponent Name="Movie_galactic"><Type>Icon</Type><Size>200 200</Size></CommandBarComponent>
  <CommandBarComponent Name="Movie_tactical"><Type>Icon</Type><Size>200 200</Size></CommandBarComponent>
  <CommandBarComponent Name="g_radar_blip"><Type>Button</Type><Icon_Texture_Name>i_radar_galactic_planet.tga</Icon_Texture_Name>
    <Selected_Texture_Name>i_radar_galactic_planet_selected.tga</Selected_Texture_Name><No_Shell>True</No_Shell><Base_Layer>3</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="g_radar_view"><Type>Button</Type><Icon_Texture_Name>i_radar_view.tga</Icon_Texture_Name><No_Shell>True</No_Shell>
    <Base_Layer>4</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="planet_info"><Type>TextButton</Type><Icon_Texture_Name>i_reinforcement_button.tga</Icon_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="g_planet_fleet"><Type>Button</Type>
    <Blank_Texture_Name> fleet_empty.tga fleet_stacks_01.tga fleet_stacks_02.tga fleet_stacks_03.tga fleet_stacks_04.tga fleet_stacks_05.tga </Blank_Texture_Name>
    <Icon_Alternate_Texture_Name>i_encyclopedia_rebel_symbol.tga i_encyclopedia_empire_symbol.tga</Icon_Alternate_Texture_Name>
    <No_Shell>True</No_Shell><Size>0.75 5</Size><Offset>3 47</Offset></CommandBarComponent>
  <CommandBarComponent Name="hero_slot_good00"><Type>TextButton</Type><Blank_Texture_Name>rebel_hero_ring.tga</Blank_Texture_Name>
    <No_Shell>True</No_Shell><Hidden>True</Hidden></CommandBarComponent>
  <CommandBarComponent Name="build_pad00"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name>
    <Group>build_pad</Group><Build_Texture_Name>i_button_build.tga</Build_Texture_Name><Drag_And_Drop>True</Drag_And_Drop></CommandBarComponent>
  <CommandBarComponent Name="build_pad01"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name>
    <Icon_Alternate_Texture_Name>i_button_units00.tga i_button_units01.tga</Icon_Alternate_Texture_Name><Can_Animate>True</Can_Animate></CommandBarComponent>
  <CommandBarComponent Name="build_pad02"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name>
    <Icon_Alternate_Texture_Name>i_button_units00.tga i_button_units01.tga</Icon_Alternate_Texture_Name><Can_Animate>True</Can_Animate></CommandBarComponent>
  <CommandBarComponent Name="b_Create_00"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name>
    <Build_Texture_Name>i_button_build.tga</Build_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_Create_01"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_Create_02"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_Create_03"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_Create_04"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_Create_05"><Type>TextButton</Type><Blank_Texture_Name>i_button_units.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_space_tab"><Type>Button</Type><Icon_Texture_Name>i_button_units.tga</Icon_Texture_Name><Group>Build_Tab</Group><Tab>True</Tab></CommandBarComponent>
  <CommandBarComponent Name="b_planet_tab"><Type>Button</Type><Icon_Texture_Name>i_button_units.tga</Icon_Texture_Name><Group>Build_Tab</Group><Tab>True</Tab></CommandBarComponent>
  <CommandBarComponent Name="b_dial"><Type>Button</Type><Icon_Alternate_Texture_Name>i_button_units.tga i_button_options.tga</Icon_Alternate_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue00"><Type>TextButton</Type><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name>
    <Build_Texture_Name>i_button_build.tga</Build_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="q1_0001"><Type>TextButton</Type><Blank_Texture_Name>i_button_unit_frame.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="q1_0002"><Type>TextButton</Type><Blank_Texture_Name>i_button_unit_frame.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="land_fleet_00"><Type>TextButton</Type><Drag_And_Drop>True</Drag_And_Drop></CommandBarComponent>
  <CommandBarComponent Name="map_window"><Type>Icon</Type><Size>512 512</Size><Scale>1.25</Scale><Color>200 200 200 255</Color></CommandBarComponent>
  <CommandBarComponent Name="unit_pad00"><Type>TextButton</Type><Blank_Texture_Name>i_button_buildings.tga</Blank_Texture_Name>
    <Icon_Alternate_Texture_Name>i_button_buildings00.tga i_button_buildings01.tga</Icon_Alternate_Texture_Name><Can_Animate>True</Can_Animate>
    <Drag_And_Drop>True</Drag_And_Drop></CommandBarComponent>
  <CommandBarComponent Name="unit_pad01"><Type>TextButton</Type><Blank_Texture_Name>i_button_buildings.tga</Blank_Texture_Name>
    <Icon_Alternate_Texture_Name>i_button_buildings00.tga i_button_buildings01.tga</Icon_Alternate_Texture_Name><Can_Animate>True</Can_Animate>
    <Drag_And_Drop>True</Drag_And_Drop></CommandBarComponent>
  <CommandBarComponent Name="unit_cap_number"><Type>TextButton</Type></CommandBarComponent>
  <CommandBarComponent Name="back_button"><Type>TextButton</Type><Icon_Texture_Name>back_button.tga</Icon_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="objective_back"><Type>TextButton</Type><Blank_Texture_Name>i_tooltip_back.tga</Blank_Texture_Name>
    <No_Shell>True</No_Shell><Base_Layer>3</Base_Layer><Color>255 255 255 80</Color><Size>266 14</Size>
    <Default_Offset>383 -180 </Default_Offset><Default_Offset_Widescreen>530 -350 </Default_Offset_Widescreen><Offset>5 2</Offset></CommandBarComponent>
  <CommandBarComponent Name="objective_header_text"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
    <Font_Point_Size>8</Font_Point_Size><Text_Color>255 255 255 255</Text_Color><Text_Color2>255 0 0 255</Text_Color2>
    <No_Shell>True</No_Shell><Base_Layer>4</Base_Layer><Left_Justified>True</Left_Justified><Size>5 18</Size></CommandBarComponent>
  <CommandBarComponent Name="g_hero"><Type>Button</Type><No_Shell>True</No_Shell><Scale>1.0</Scale>
    <Icon_Alternate_Texture_Name>i_icon_hero_you.tga i_icon_hero_enemy.tga i_icon_rebel_hero.tga i_icon_empire_hero.tga i_icon_underworld_hero.tga</Icon_Alternate_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="objective_text"><Type>TextButton</Type><Font_Name>Arial</Font_Name><Font_Point_Size>7</Font_Point_Size>
    <Text_Color>255 255 255 255</Text_Color><Text_Color2>128 128 128 255</Text_Color2><No_Shell>True</No_Shell><Base_Layer>4</Base_Layer>
    <Left_Justified>True</Left_Justified><Size>40 16</Size></CommandBarComponent>
  <CommandBarComponent Name="objective_icon"><Type>TextButton</Type><Icon_Texture_Name>checked_box.tga</Icon_Texture_Name>
    <Icon_Alternate_Texture_Name>failed_box.tga</Icon_Alternate_Texture_Name><Size>16 16</Size><Base_Layer>4</Base_Layer></CommandBarComponent>
</CommandBarComponents>
)";

// GALACTIC_DIALOGS batch: battle prompt (§1), holocron flash (§2), auto-resolve text (§3), organiser gating (§4), command
// bar details (§5), shell anchors.
const char* kGalacticDialogsXml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="i_main_organize"><Model_Name>i_galactic_organize.alo</Model_Name><Type>Shell</Type>
    <Model_Offset_X>False</Model_Offset_X><Model_Offset_Y>True</Model_Offset_Y><Hidden>True</Hidden></CommandBarComponent>
  <CommandBarComponent Name="tutorial_text"><Type>TextButton</Type><Scale>0.95</Scale><Font_Point_Size>6</Font_Point_Size>
    <Font_Name>EmpireAtWar-Medium</Font_Name><Size>64 11</Size><Text_Offset>0 -33</Text_Offset></CommandBarComponent>
  <CommandBarComponent Name="pending_battle_shell"><Model_Name>i_attack_mode_choice.alo</Model_Name><Type>Shell</Type>
    <Model_Offset_X>False</Model_Offset_X><Model_Offset_Y>True</Model_Offset_Y><Manual_Offset>True</Manual_Offset>
    <Tutorial_Scene>True</Tutorial_Scene><Hidden>True</Hidden></CommandBarComponent>
  <CommandBarComponent Name="story_pending_battle_shell"><Model_Name>i_attack_mode_single.alo</Model_Name><Type>Shell</Type>
    <Model_Offset_X>False</Model_Offset_X><Model_Offset_Y>True</Model_Offset_Y><Manual_Offset>True</Manual_Offset>
    <Tutorial_Scene>True</Tutorial_Scene><Hidden>True</Hidden></CommandBarComponent>
  <CommandBarComponent Name="text_attack_choice"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
    <Font_Point_Size>7</Font_Point_Size><Text_Color>150 187 227 255</Text_Color><Base_Layer>9</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="choice_button_left"><Type>TextButton</Type><Mouse_Over_Texture_Name>i_attack_mode_rollover.tga</Mouse_Over_Texture_Name>
    <Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>7</Font_Point_Size><Text_Color>255 64 64 255</Text_Color><Base_Layer>9</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="choice_button_right"><Type>TextButton</Type><Mouse_Over_Texture_Name>i_attack_mode_rollover.tga</Mouse_Over_Texture_Name>
    <Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>7</Font_Point_Size><Text_Color>255 64 64 255</Text_Color><Base_Layer>9</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="graph_left"><Type>Button</Type>
    <Blank_Texture_Name>fleet_empty.tga fleet_stacks_01.tga fleet_stacks_02.tga fleet_stacks_03.tga fleet_stacks_04.tga fleet_stacks_05.tga</Blank_Texture_Name>
    <Offset>3 0</Offset><Size>0.75 0</Size><Base_Layer>9</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="graph_right"><Type>Button</Type>
    <Blank_Texture_Name>fleet_empty.tga fleet_stacks_01.tga fleet_stacks_02.tga fleet_stacks_03.tga fleet_stacks_04.tga fleet_stacks_05.tga</Blank_Texture_Name>
    <Offset>3 0</Offset><Size>0.75 0</Size><Base_Layer>9</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="text_attack_single"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name><Base_Layer>9</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="attack_button_single"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name><Base_Layer>9</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="Text_Planet"><Type>TextButton</Type><Font_Name>EmpireAtWar-Bold</Font_Name><Font_Point_Size>9</Font_Point_Size><Max_Text_Width>110</Max_Text_Width></CommandBarComponent>
  <CommandBarComponent Name="Text_Planetary_Income"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name></CommandBarComponent>
  <CommandBarComponent Name="Text_Allegiance_A"><Type>Icon</Type>
    <Icon_Alternate_Texture_Name>i_rebel_symbol.tga i_empire_symbol.tga i_underworld_symbol.tga</Icon_Alternate_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_story_arc_g"><Type>Button</Type><Blank_Texture_Name>i_holocron.tga</Blank_Texture_Name>
    <Flash_Texture_Name>i_holocron_flash.tga</Flash_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_Create_00"><Type>TextButton</Type><Blank_Texture_Name>i_button_pad_rebel.tga i_button_pad_empire.tga</Blank_Texture_Name>
    <Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size><Text_Outline>True</Text_Outline></CommandBarComponent>
  <CommandBarComponent Name="b_Create_01"><Type>TextButton</Type><Blank_Texture_Name>i_button_pad_rebel.tga i_button_pad_empire.tga</Blank_Texture_Name>
    <Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size></CommandBarComponent>
  <CommandBarComponent Name="queue00"><Type>TextButton</Type><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name><Tooltip_Text>TEXT_TOOLTIP_PRODUCTION_QUEUE</Tooltip_Text></CommandBarComponent>
  <CommandBarComponent Name="queue01"><Type>Button</Type><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue02"><Type>Button</Type><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue03"><Type>Button</Type><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue04"><Type>Button</Type><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue05"><Type>TextButton</Type><Blank_Texture_Name>i_button_hologram_land.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue06"><Type>Button</Type><Blank_Texture_Name>i_button_hologram_land.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue07"><Type>Button</Type><Blank_Texture_Name>i_button_hologram_land.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue08"><Type>Button</Type><Blank_Texture_Name>i_button_hologram_land.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="queue09"><Type>Button</Type><Blank_Texture_Name>i_button_hologram_land.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="g_planet_name"><Type>TextButton</Type><No_Shell>True</No_Shell><Offset>30 0</Offset></CommandBarComponent>
  <CommandBarComponent Name="g_planet_fleet"><Type>Button</Type>
    <Blank_Texture_Name>fleet_empty.tga fleet_stacks_01.tga fleet_stacks_02.tga fleet_stacks_03.tga fleet_stacks_04.tga fleet_stacks_05.tga</Blank_Texture_Name>
    <Icon_Alternate_Texture_Name>i_encyclopedia_rebel_symbol.tga i_encyclopedia_empire_symbol.tga</Icon_Alternate_Texture_Name>
    <No_Shell>True</No_Shell><Size>0.75 0</Size><Offset>3 47</Offset><Default_Offset>36 42</Default_Offset></CommandBarComponent>
  <CommandBarComponent Name="g_planet_land_forces"><Type>Button</Type>
    <Blank_Texture_Name>fleet_empty.tga fleet_stacks_01.tga fleet_stacks_02.tga fleet_stacks_03.tga fleet_stacks_04.tga fleet_stacks_05.tga</Blank_Texture_Name>
    <No_Shell>True</No_Shell><Size>0.75 0</Size><Offset>3 5</Offset></CommandBarComponent>
</CommandBarComponents>
)";

void test_galactic_dialogs() {
    ComponentTable table;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kGalacticDialogsXml), "gd.xml");
    table.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    for (const char* n : {"fleet_empty.tga", "fleet_stacks_01.tga", "fleet_stacks_02.tga", "fleet_stacks_03.tga", "fleet_stacks_04.tga",
                          "fleet_stacks_05.tga"})
        atlas.add({n, 0, 0, 36, 45, true});
    for (const char* n : {"i_button_pad_rebel.tga", "i_button_pad_empire.tga", "i_button_units.tga"}) atlas.add({n, 40, 0, 56, 56, true});
    for (const char* n : {"i_button_hologram.tga", "i_button_hologram_land.tga"}) atlas.add({n, 100, 0, 79, 79, true});
    atlas.add({"i_empire_symbol.tga", 180, 0, 21, 21, true});
    atlas.add({"i_holocron.tga", 200, 0, 24, 25, true});
    atlas.add({"i_holocron_flash.tga", 224, 0, 24, 25, true});
    auto raster = make_box_rasterizer();
    FontCache fonts(*raster);
    TextDatabase td;
    td.add("TEXT_TACTICAL_SPACE_BATTLE_IS_PENDING", u": SPACE BATTLE IMMINENT!");
    td.add("TEXT_BUTTON_BEGIN", u"Begin");
    td.add("TEXT_BUTTON_RESOLVE_BATTLE", u"Auto-Resolve");
    td.add("TEXT_AR_SPACE_WIN_MINOR", u"##0 minor space victory at ##1. Ships lost: ##2");
    td.add("TEXT_AR_HERO_LOSS", u"##0 defeated at ##1");
    GalacticHud hud;
    hud.init(table, atlas, fonts, &td);
    hud.resize(1024, 768);

    // Shell anchors: organiser origin = canvas centre (top edge - 384), attack banners: model y 92 on the top edge.
    {
        const ShellBone b[1] = {{"x", 10.0f, 50.0f, 0.0f, {}, {}}};
        const Vec2f org = shell_anchor_offset(table[static_cast<size_t>(table.find("i_main_organize"))], b, hud.canvas());
        const Vec2f pend = shell_anchor_offset(table[static_cast<size_t>(table.find("pending_battle_shell"))], b, hud.canvas());
        CHECK(org.x == 0.0f && org.y == 0.0f && pend.x == 0.0f && pend.y == 384.0f - 92.0f);
    }

    std::vector<GalacticPlanetInfo> planets(1);
    planets[0].planet = 55;
    planets[0].name = U"Kuat";
    planets[0].credits = 120;
    planets[0].income = -1250;
    planets[0].selected = true;
    planets[0].owner_color = Rgba8{60, 120, 255, 255};
    planets[0].allegiance = 1;
    GalacticHudFrame f;
    GalacticCameraController cam;
    f.view = make_view(cam.params(4.0f / 3.0f), 1024, 768);
    f.planets = planets;
    f.holocron_flash = true;
    f.providers.build_options = [](uint32_t, std::vector<GalacticBuildOption>& out) {
        GalacticBuildOption a;
        a.type_index = 3;
        a.icon = "i_button_units.tga";
        a.structure = true;
        a.cost = 1500;
        a.space = true;
        out.push_back(a);
        a.space = false;
        a.enabled = false;
        out.push_back(a);
    };
    f.providers.build_queue = [](std::vector<HudQueueEntry>& out) {
        HudQueueEntry e;
        e.type_index = 1;
        e.progress = 0.189f;
        out.push_back(e);  // space -> queue00
        e.progress = 0.0f;
        e.land = true;
        out.push_back(e);  // ground -> queue05
        e.land = false;
        e.index = 1;
        out.push_back(e);  // space -> queue01
    };
    const HudConstants foc_consts{};
    hud.build(f);
    auto state = [&](const char* n) { return hud.buttons().find_state(static_cast<uint32_t>(table.find(n))); };
    auto has_hit = [&](const char* n) {
        const int32_t ci = table.find(n);
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == ci) return true;
        return false;
    };
    // §5.3 resource panel: planet name in capitals and owner colour, owner emblem, holocron flash.
    {
        const ButtonRuntime* tp = state("Text_Planet");
        const ButtonRuntime* al = state("Text_Allegiance_A");
        const ButtonRuntime* ho = state("b_story_arc_g");
        CHECK(tp && tp->text == U"KUAT" && tp->text_color_set && tp->text_color.b == 255 && tp->text_color.r == 60);
        // t45: a negative amount still shows; only the sentinel blanks it.
        const ButtonRuntime* pi = state("Text_Planetary_Income");
        CHECK(pi && pi->text == U"$ -1,250" && pi->text_color_set);
        CHECK(al && !al->hidden && al->alt == 1 && ho && ho->flash);
        // D12: the name's line is centred on the bone (25.jpg), not hung half a line below it.
        const Vec2f bone = hud.layout().placement(static_cast<uint32_t>(table.find("Text_Planet"))).center;
        float name_top = -1e9f;
        for (const HudQuad& q : hud.draw_list().items(0, HudList::Text))
            if (std::fabs(0.5f * (q.min.x + q.max.x) - bone.x) < 20.0f && q.min.y < bone.y + 20.0f) name_top = std::max(name_top, q.max.y);
        CHECK(name_top > bone.y + 1.0f);
        // t47: a name wider than Max_Text_Width stays on one line, inside it.
        auto below_name = [&] {  // the owner's colour on the row under the name's line
            int32_t n = 0;
            for (const HudQuad& q : hud.draw_list().items(0, HudList::Text))
                if (q.color.r == 60 && q.color.b == 255 && std::fabs(0.5f * (q.min.x + q.max.x) - bone.x) < 60.0f &&
                    0.5f * (q.min.y + q.max.y) < bone.y - 8.0f && 0.5f * (q.min.y + q.max.y) > bone.y - 30.0f)
                    ++n;
            return n;
        };
        const int32_t below_short = below_name();
        const float max_w = table[static_cast<size_t>(table.find("Text_Planet"))].max_text_width;
        const int32_t name_font = fonts.font("EmpireAtWar-Bold", 9.0f, hud.canvas().screen_height);
        planets[0].name = U"KUAT";
        while (static_cast<float>(fonts.measure(name_font, planets[0].name)) * hud.canvas().units_per_pixel_x < 1.5f * max_w) planets[0].name += U" KUAT";
        hud.build(f);
        const float limit = 0.5f * max_w + 2.0f;
        float left = 1e9f, right = -1e9f;
        for (const HudQuad& q : hud.draw_list().items(0, HudList::Text))
            if (q.color.r == 60 && q.color.b == 255 && std::fabs(0.5f * (q.min.x + q.max.x) - bone.x) < 150.0f &&
                std::fabs(0.5f * (q.min.y + q.max.y) - bone.y) < 8.0f) {
                left = std::min(left, q.min.x);
                right = std::max(right, q.max.x);
            }
        CHECK(below_name() == below_short && left >= bone.x - limit && right <= bone.x + limit);
        planets[0].name = U"Kuat";
        hud.build(f);
    }
    // §5.1.1 pads: the land tab (the start) lists the ground option on an amber pad (index 0), the space tab the space one
    // on a blue pad (1); cost not in text2 (drawn at the bottom).
    {
        const ButtonRuntime* c0 = state("b_Create_00");
        CHECK(c0 && c0->alt == 0 && c0->text2.empty() && hud.stats().build_buttons == 1);
        hud.set_build_tab(true);
        hud.build(f);
        c0 = state("b_Create_00");
        CHECK(c0 && c0->alt == 1 && hud.stats().build_buttons == 1);
        hud.set_build_tab(false);
        hud.build(f);
    }
    // §5.2 queue: space entries on queue00.., ground on queue05...
    CHECK(has_hit("queue00") && has_hit("queue01") && has_hit("queue05") && !has_hit("queue02") && !has_hit("queue06") &&
          hud.stats().queue_entries == 3);
    {  // #727 0x3e6220: the space queue's pads take Left_Queue_Tint, the ground queue's Right_Queue_Tint
        const ButtonRuntime* q0 = state("queue00");
        const ButtonRuntime* q1 = state("queue01");
        const ButtonRuntime* q5 = state("queue05");
        CHECK(q0 && q1 && q5 && q0->tint == foc_consts.left_queue_tint && q1->tint == foc_consts.left_queue_tint &&
              q5->tint == foc_consts.right_queue_tint && !(q0->tint == q5->tint));
        // #1842 (same loop): the first entry of each queue shows its dial and "%d%%"; a waiting entry has no text and
        // a full dial, which draws nothing over its icon.
        CHECK(q0 && q0->text == U"18%" && std::fabs(q0->build_fill - 18.9f) < 1e-3f);
        CHECK(q5 && q5->text == U"0%" && q5->build_fill == 0.0f);
        CHECK(q1 && q1->text.empty() && q1->build_fill == 100.0f);
    }
    {
        const ComponentPlacement& q0 = hud.layout().placement(static_cast<uint32_t>(table.find("queue00")));
        CHECK(q0.placed && std::fabs(q0.center.y - (-384.0f + 174.0f)) < 1e-3f);  // dome row (fallback = the bone)
    }
    // §4 organiser: shown with organize_open and the advanced map closed.
    CHECK(hud.stats().organize_shown);
    {
        GalacticHudFrame g = f;
        g.advanced_map_open = true;
        hud.build(g);
        CHECK(!hud.stats().organize_shown);
        bool org_off = false;
        for (const GalacticShellVisibility& v : hud.shell_visibility())
            org_off = org_off || (v.component == static_cast<uint32_t>(table.find("i_main_organize")) && !v.visible);
        CHECK(org_off);
    }
    // #71 t06 (legacy docs/re/HUD_GAPS.md §2.1 [H]): no component tooltip while a HUD modal is up (HUD +0x26a0 > 0: the
    // battle-pending shells); it comes back once the modal is gone.
    {
        const int32_t tip = table.find("queue00");  // Tooltip_Text TEXT_TOOLTIP_PRODUCTION_QUEUE
        CHECK(tip >= 0 && !table[static_cast<size_t>(tip)].tooltip_text.empty());
        hud.build(f);  // the bar back (the block above left the advanced map open)
        RoutedInput ri;
        ri.hover_component = tip;
        std::vector<commands::EventData> cmds;
        hud.update_input(ri, false, false, 20.0, cmds);
        hud.update_input(ri, false, false, 21.0, cmds);
        GalacticHudFrame g = f;
        g.time = 21.0;
        hud.build(g);
        CHECK(tip >= 0 && hud.tooltip().component() == tip && hud.stats().tooltip);
        g.battle.active = true;
        g.battle.planet = U"Kuat";
        hud.build(g);
        CHECK(!hud.tooltip().active() && !hud.stats().tooltip);
        g.battle.active = false;
        hud.build(g);
        CHECK(tip >= 0 && hud.tooltip().component() == tip && hud.stats().tooltip);
        g.dialog_has_focus = true;  // #75 t05: opening a menu clears an already-visible tooltip
        hud.build(g);
        CHECK(!hud.tooltip().active() && !hud.stats().tooltip);
        hud.update_input(RoutedInput{}, false, false, 22.0, cmds);  // the cursor leaves
    }
    // §1 battle prompt: none by default.
    CHECK(!hud.stats().battle_prompt && !has_hit("choice_button_left"));
    auto click = [&](const char* n, std::vector<HudAction>& acts) {
        const int32_t ci = table.find(n);
        RoutedInput ri;
        ri.hover_component = ci;
        ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, ci, 0, 0}, {HudPointerEvent::Kind::Release, Button::Left, ci, 0, 0},
                  {HudPointerEvent::Kind::Click, Button::Left, ci, 0, 0}};
        std::vector<commands::EventData> cmds;
        hud.update_input(ri, false, false, 1.0, cmds, &acts);
    };
    {
        GalacticHudFrame g = f;
        g.battle.active = true;
        g.battle.planet = U"Kuat";
        g.battle.left = {"i_button_units.tga", 12, -1};
        g.battle.right = {"", 3, 2};
        hud.build(g);
        CHECK(hud.stats().battle_prompt && !hud.stats().battle_prompt_shell && hud.stats().battle_graphs == 2 &&
              has_hit("choice_button_left") && has_hit("choice_button_right") && !has_hit("attack_button_single"));
        bool pend_on = false, story_off = false;
        for (const GalacticShellVisibility& v : hud.shell_visibility()) {
            pend_on = pend_on || (v.component == static_cast<uint32_t>(table.find("pending_battle_shell")) && v.visible);
            story_off = story_off || (v.component == static_cast<uint32_t>(table.find("story_pending_battle_shell")) && !v.visible);
        }
        CHECK(pend_on && story_off);
        // Title at the top-centre banner spot (8 units below the top edge), buttons 45 below.
        const ComponentPlacement& t = hud.layout().placement(static_cast<uint32_t>(table.find("text_attack_choice")));
        const ComponentPlacement& l = hud.layout().placement(static_cast<uint32_t>(table.find("choice_button_left")));
        CHECK(t.placed && std::fabs(t.center.y - 376.0f) < 1e-3f && std::fabs(l.center.y - 339.0f) < 1e-3f && l.center.x < 0.0f);
        std::vector<HudAction> acts;
        click("choice_button_left", acts);
        click("choice_button_right", acts);
        CHECK(acts.size() == 2 && acts[0].kind() == HudAction::Kind::BattleBegin && acts[1].kind() == HudAction::Kind::BattleAutoResolve);
        g.battle.single = true;
        hud.build(g);
        CHECK(hud.stats().battle_prompt && has_hit("attack_button_single") && !has_hit("choice_button_right"));
        acts.clear();
        click("attack_button_single", acts);
        CHECK(acts.size() == 1 && acts[0].kind() == HudAction::Kind::BattleBegin);
    }
    // §2.1 / §3.1 screen text and the auto-resolve result line.
    {
        for (bool space : {false, true})
            for (int32_t magnitude : {0, 1, 2})
                CHECK(auto_resolve_text(&td, space, true, magnitude, U"Empire", U"Kuat", 4).empty());
        const std::u32string ar = auto_resolve_text(&td, true, false, 2, U"Empire", U"Kuat", 4);
        CHECK(ar == U"Empire minor space defeat at Kuat. Ships lost: 4");
        CHECK(auto_resolve_hero_loss_text(&td, U"Boba Fett", U"Kuat") == U"Boba Fett defeated at Kuat");
        CHECK(auto_resolve_text(nullptr, false, false, 0, U"Rebels", U"Kuat", 9) == U"Rebels major land defeat at Kuat. Units lost: 9");
        const GalacticScreenText lines[2] = {{U"The mission holocron has been updated.", Rgba8{255, 255, 255, 255}, 255},
                                             {ar, kAutoResolveTextColor, 255}};
        GalacticHudFrame g = f;
        // Text quads per layer without the lines, then with them: the lines land on kScreenTextLayer only, a layer the
        // frame order draws before the GUI dialogs (an open Save dialog covers them).
        hud.build(f);
        std::vector<size_t> before(kHudLayers);
        for (uint32_t l = 0; l < kHudLayers; ++l) before[l] = hud.draw_list().items(l, HudList::Text).size();
        g.screen_text = lines;
        hud.build(g);
        CHECK(hud.stats().screen_text_lines == 2);
        const auto& notices = hud.draw_list().items(kScreenTextLayer, HudList::Text);
        CHECK(notices.size() > before[kScreenTextLayer] && notices[before[kScreenTextLayer]].min.y > 300.0f);
        CHECK(notices.size() > before[kScreenTextLayer] && notices[before[kScreenTextLayer]].min.x < -490.0f);
        for (uint32_t l = 0; l < kHudLayers; ++l)
            CHECK((hud.draw_list().items(l, HudList::Text).size() > before[l]) == (l == kScreenTextLayer));
        bool text_drawn = false, dialogs_after = false;
        for (const HudFrameStep& step : hud_frame_steps()) {
            if (step.kind == HudStepKind::Layers && step.first <= kScreenTextLayer && kScreenTextLayer <= step.last) text_drawn = true;
            if (step.kind == HudStepKind::Dialogs) dialogs_after = text_drawn;
        }
        CHECK(dialogs_after);
        const GalacticScreenText multiline[] = {{U"First line\nSecond line"}, {U"Hidden", {}, 0}};
        g.screen_text = multiline;
        hud.build(g);
        CHECK(hud.stats().screen_text_lines == 2);

        ComponentTable partial;
        const auto xml = data::XmlDocument::parse(
            R"(<Components><CommandBarComponent Name="tutorial_text"><Font_Point_Size>6</Font_Point_Size></CommandBarComponent></Components>)",
            "partial.xml");
        partial.parse(xml.root());
        FontCache custom(*raster);
        DefaultFonts defaults;
        defaults.text_face = "Arial";
        custom.set_defaults(defaults);
        CHECK(story_text_look(partial, custom, hud.canvas()).style.font == custom.font("Arial", 6, 768, 1, true));
        // #1597: the ten row intervals from the date to Tibrin's shipyard span 210 px at 1440p.
        const auto wide = HudCanvas::make(2560, 1440);
        const auto look = story_text_look(partial, custom, wide);
        CHECK(std::abs(look.line_step / wide.units_per_pixel_y * 10.0f - 210.0f) < 0.01f);

        // #1597: TR moves the transmission column below its resource bar. At 6 pt
        // the box font advances 6 px. Retail wraps before scaling the glyphs.
        const GalacticScreenText notice[] = {{std::u32string(42, U'A') + U" " + std::u32string(43, U'B')}};
        g.screen_text = notice;
        hud.build(g);
        CHECK(hud.stats().screen_text_lines == 2);
        const GalacticScreenText fits[] = {{std::u32string(83, U'A')}};
        g.screen_text = fits;
        hud.build(g);
        CHECK(hud.stats().screen_text_lines == 1);
        const auto& quads = hud.draw_list().items(kScreenTextLayer, HudList::Text);
        CHECK(!quads.empty());
        if (!quads.empty()) {
            const auto& last = quads.back();
            CHECK(last.min.y < 345 && last.min.y > 330);
            CHECK(std::abs((last.max.x - last.min.x) - 4.75f) < 0.01f);
        }
    }
    // GALAXY_MAP_PRESENTATION §1: fleet buttons around the planet (slot 0 / 2 at -/+36, 42; slot 1 at 0, 47), land forces
    // at (0, 5); enemy fleet to slot 0 and the own slot-0 fleet to slot 2 when the orbit is not the local player's; the
    // stack depth from the unit count; no faction emblem.
    {
        std::vector<GalacticPlanetInfo> ps(1);
        ps[0].planet = 77;
        ps[0].name = U"Nal Hutta";
        ps[0].orbit_local = false;
        GalacticPlanetStack own;
        own.slot = 0;
        own.units = 12;  // 3 layers
        own.icon = "i_button_units.tga";
        own.owner_color = {40, 90, 220, 255};  // §1.4 secondary colour = the owner faction's [M: tints the stack texture]
        GalacticPlanetStack foe;
        foe.slot = 1;
        foe.enemy = true;
        foe.owner_color = {200, 40, 40, 255};
        foe.units = 4;  // 1 layer
        GalacticPlanetStack land;
        land.land = true;
        land.units = 30;  // capped at 5
        ps[0].stacks = {own, foe, land};
        GalacticHudFrame g = f;
        g.planets = ps;
        g.providers = {};
        hud.build(g);
        CHECK(hud.stats().stack_icons == 3);
        std::vector<Vec2f> stacks;
        std::vector<Rgba8> tints;
        bool emblem = false;
        for (const HudQuad& q : hud.draw_list().items(0, HudList::Alpha)) {
            const float w = q.max.x - q.min.x, h = q.max.y - q.min.y;
            if (std::fabs(w - 36.0f) < 0.01f && std::fabs(h - 45.0f) < 0.01f) {  // the art at Scale 1 (base 40.jpg)
                stacks.push_back({0.5f * (q.min.x + q.max.x), 0.5f * (q.min.y + q.max.y)});
                tints.push_back(q.color);
            }
        }
        {  // the stack textures carry the owners' colours (own blue, enemy red, land white); the unit icon stays white
            int blue = 0, red = 0, white = 0;
            for (const Rgba8& c : tints) {
                blue += c.r == 40 && c.g == 90 && c.b == 220 ? 1 : 0;
                red += c.r == 200 && c.g == 40 && c.b == 40 ? 1 : 0;
                white += c.r == 255 && c.g == 255 && c.b == 255 ? 1 : 0;
            }
            CHECK(blue == 1 && red == 1 && white == 1);
        }
        for (const HudQuad& q : hud.draw_list().items(0, HudList::Alpha)) emblem = emblem || (q.max.x - q.min.x) == 15.75f;  // 21 x 0.75
        std::sort(stacks.begin(), stacks.end(), [](Vec2f a, Vec2f b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
        CHECK(stacks.size() == 3 && !emblem);
        if (stacks.size() == 3) {
            // x order: slot 0 (enemy, -36), land (0, +5), slot 2 (own, +36).
            CHECK(std::fabs(stacks[2].x - stacks[0].x - 72.0f) < 0.01f && std::fabs(stacks[0].y - stacks[2].y) < 0.01f &&
                  std::fabs(stacks[0].y - stacks[1].y - 37.0f) < 0.01f);
        }
        // #157: an own fleet's name shows under its button in the owner's colour; without a name, nothing.
        CHECK(hud.stats().fleet_names == 0);
        ps[0].stacks[0].name = U"Home Fleet";  // g.planets views ps
        hud.build(g);
        CHECK(hud.stats().fleet_names == 1);
        float lo = 1e9f, hi = -1e9f, top = -1e9f;
        bool blue = false;
        for (const HudQuad& q : hud.draw_list().items(0, HudList::Text))
            if (q.color.r == 40 && q.color.g == 90 && q.color.b == 220) {
                blue = true;
                lo = std::min(lo, q.min.x);
                hi = std::max(hi, q.max.x);
                top = std::max(top, q.max.y);
            }
        CHECK(blue && stacks.size() == 3);
        if (blue && stacks.size() == 3)  // centred under the own stack (slot 2, the right one), below its art
            CHECK(std::fabs(0.5f * (lo + hi) - stacks[2].x) < 1.0f && top < stacks[2].y - 22.0f);
    }
    std::printf("galactic dialogs: prompt / queue / pads / organiser / resource panel / planet stacks ok\n");
}

// #1028: the organiser's Base Layout bar (advanced_planetary, Base_Layer 3) and its caption (Text_Land_Fleet, Base_Layer 4,
// the retail XML's fields and bones). The caption sits on the bar as one line inside Max_Text_Width, and a click on it
// reaches the bar (the planet map), not the text.
void test_base_layout_caption() {
    const char* xml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="i_main_organize"><Model_Name>i_galactic_organize.alo</Model_Name><Type>Shell</Type>
    <Model_Offset_X>False</Model_Offset_X><Model_Offset_Y>True</Model_Offset_Y><Hidden>True</Hidden></CommandBarComponent>
  <CommandBarComponent Name="advanced_planetary"><Type>Button</Type><Blank_Texture_Name>advance_build_button.tga</Blank_Texture_Name>
    <Base_Layer>3</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="Text_Land_Fleet"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>10</Font_Point_Size>
    <Max_Text_Width>110</Max_Text_Width><Text_Offset2>0 -20</Text_Offset2><Base_Layer>4</Base_Layer></CommandBarComponent>
</CommandBarComponents>
)";
    ComponentTable table;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "bl.xml");
    table.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    atlas.add({"advance_build_button.tga", 0, 0, 220, 24, true});
    auto raster = make_box_rasterizer();
    FontCache fonts(*raster);
    TextDatabase td;
    td.add("TEXT_BASE_LAYOUT", u"Base Layout Base");  // about 1.5 x Max_Text_Width: wrapped onto two lines before
    GalacticHud hud;
    hud.init(table, atlas, fonts, &td);
    const auto org = static_cast<uint32_t>(table.find("i_main_organize"));
    auto bone = [](const char* n, float x, float y) {
        ShellBone b;
        b.name = n;
        b.x = x;
        b.y = y;
        return b;
    };
    hud.layout().set_shell_bones(org, {bone("advanced_planetary", -18.0f, 36.0f), bone("Text_Land_Fleet", 0.0f, 36.0f)});
    hud.layout().set_shell_active(org, true);
    hud.resize(1024, 768);
    GalacticHudFrame f;
    GalacticCameraController cam;
    f.view = make_view(cam.params(4.0f / 3.0f), 1024, 768);
    f.organize_open = true;
    hud.build(f);
    const ComponentPlacement& cap = hud.layout().placement(static_cast<uint32_t>(table.find("Text_Land_Fleet")));
    CHECK(cap.placed && cap.from_bone);
    // The click on the caption's centre is the bar's.
    const Vec2f px = hud.canvas().canvas_to_pixel(cap.center.x, cap.center.y);
    const int32_t hit = hud.hit_test(static_cast<int32_t>(px.x), static_cast<int32_t>(px.y));
    CHECK(hit == table.find("advanced_planetary"));
    {
        RoutedInput ri;
        ri.hover_component = hit;
        ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, hit, 0, 0}, {HudPointerEvent::Kind::Release, Button::Left, hit, 0, 0},
                  {HudPointerEvent::Kind::Click, Button::Left, hit, 0, 0}};
        std::vector<commands::EventData> cmds;
        std::vector<HudAction> acts;
        hud.update_input(ri, false, false, 1.0, cmds, &acts);
        CHECK(acts.size() == 1 && acts[0].as<hud_act::ButtonPress>() &&
              acts[0].as<hud_act::ButtonPress>()->id == CommandButton::AdvancedPlanetary);
    }
    // One line centred on the bone (the bar), inside Max_Text_Width.
    const float max_w = table[static_cast<size_t>(table.find("Text_Land_Fleet"))].max_text_width;
    float left = 1e9f, right = -1e9f, low = 1e9f, high = -1e9f;
    int32_t glyphs = 0;
    for (uint32_t l = 0; l < kHudLayers; ++l)
        for (const HudQuad& q : hud.draw_list().items(l, HudList::Text)) {
            left = std::min(left, q.min.x);
            right = std::max(right, q.max.x);
            low = std::min(low, q.min.y);
            high = std::max(high, q.max.y);
            ++glyphs;
        }
    std::printf("base layout caption: %d glyphs, x %.1f..%.1f, y %.1f..%.1f (bone %.1f, %.1f)\n", glyphs, static_cast<double>(left),
                static_cast<double>(right), static_cast<double>(low), static_cast<double>(high), static_cast<double>(cap.center.x),
                static_cast<double>(cap.center.y));
    CHECK(glyphs > 0 && left >= cap.center.x - 0.5f * max_w - 2.0f && right <= cap.center.x + 0.5f * max_w + 2.0f);
    CHECK(low < cap.center.y && high > cap.center.y && high - low < 20.0f);  // one line through the bone
    // Hidden with no ground picture (#1029: a destroyed or space-only planet): no text.
    f.planet_destroyed = true;
    hud.build(f);
    int32_t hidden_glyphs = 0;
    for (uint32_t l = 0; l < kHudLayers; ++l) hidden_glyphs += static_cast<int32_t>(hud.draw_list().items(l, HudList::Text).size());
    CHECK(hidden_glyphs == 0);
    std::printf("base layout caption: on the bar, one line, click opens the map ok\n");
}

// #1068: the close-up's structure row (Planet_structure_00..08, 0x3e8a80 -> 0x3e1280 [H]). The planet's visible special
// structures fill the pads from 00 with their icons; then the empty pads show while their index is under the planet type's
// Special_Structures_Land, alpha 0x80 when the local player cannot see the structures; the rest are hidden.
void test_organiser_structure_row() {
    CHECK(galactic_structure_pads_shown(0, 8, 9) == 8 && galactic_structure_pads_shown(0, 12, 9) == 9);
    CHECK(galactic_structure_pads_shown(3, 2, 9) == 3 && galactic_structure_pads_shown(11, 0, 9) == 9);
    CHECK(galactic_structure_pads_shown(0, -1, 9) == 0 && galactic_structure_pads_shown(2, -1, 9) == 2);
    std::string xml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="i_main_organize"><Model_Name>i_galactic_organize.alo</Model_Name><Type>Shell</Type>
    <Model_Offset_X>False</Model_Offset_X><Model_Offset_Y>True</Model_Offset_Y><Hidden>True</Hidden></CommandBarComponent>
)";
    for (int k = 0; k < 9; ++k) {
        char n[320];
        std::snprintf(n, sizeof n,
                      "  <CommandBarComponent Name=\"Planet_structure_%02d\"><Type>Button</Type><Blank_Texture_Name>i_button_units00.tga"
                      "</Blank_Texture_Name><Icon_Texture_Name>i_planet_slot_unavailable.tga</Icon_Texture_Name></CommandBarComponent>\n",
                      k);
        xml += n;
    }
    xml += "</CommandBarComponents>\n";
    ComponentTable table;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "sr.xml");
    table.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    for (const char* n : {"i_button_units00.tga", "i_planet_slot_unavailable.tga", "i_button_barracks.tga"}) atlas.add({n, 0, 0, 40, 40, true});
    auto raster = make_box_rasterizer();
    FontCache fonts(*raster);
    GalacticHud hud;
    hud.init(table, atlas, fonts, nullptr);
    const auto org = static_cast<uint32_t>(table.find("i_main_organize"));
    std::vector<ShellBone> bones;
    for (int k = 0; k < 9; ++k) {  // the retail bones: centre-out, 48 apart (00 at -1, 01 right, 02 left, ...)
        ShellBone b;
        char n[32];
        std::snprintf(n, sizeof n, "Planet_structure_%02d", k);
        b.name = n;
        b.x = -1.0f + 48.0f * static_cast<float>((k + 1) / 2) * (k % 2 == 1 ? 1.0f : -1.0f);
        b.y = -135.0f;
        bones.push_back(b);
    }
    hud.layout().set_shell_bones(org, bones);
    hud.layout().set_shell_active(org, true);
    hud.resize(1024, 768);
    GalacticHudFrame f;
    GalacticCameraController cam;
    f.view = make_view(cam.params(4.0f / 3.0f), 1024, 768);
    f.organize_open = true;
    auto pad = [&](int k) -> const ButtonRuntime* {
        char n[32];
        std::snprintf(n, sizeof n, "Planet_structure_%02d", k);
        return hud.buttons().find_state(static_cast<uint32_t>(table.find(n)));
    };
    auto shown = [&] {
        int32_t n = 0;
        for (int k = 0; k < 9; ++k) n += pad(k) && !pad(k)->hidden ? 1 : 0;
        return n;
    };
    // Coruscant on day 1 (retail-1022-1027-coruscant-closeup): Special_Structures_Land 8, no structure -> pads 00..07.
    f.structure_slots = 8;
    hud.build(f);
    CHECK(shown() == 8 && pad(8) && pad(8)->hidden && pad(7) && !pad(7)->hidden);
    CHECK(pad(0)->icon_override.empty() && pad(0)->tint.a == 255);
    // A built structure takes pad 00 with its icon; the empty pads are untouched.
    const std::vector<std::string> icons{"i_button_barracks.tga"};
    f.structure_icons = icons;
    f.structure_slots = 3;
    hud.build(f);
    CHECK(shown() == 3 && pad(0)->icon_override == "i_button_barracks.tga" && pad(1)->icon_override.empty());
    // A foreign planet whose structures the player cannot see: no icons, the empty pads at alpha 0x80.
    f.structure_icons = {};
    f.structures_seen = false;
    hud.build(f);
    CHECK(shown() == 3 && pad(0)->icon_override.empty() && pad(0)->tint.a == 0x80 && pad(2)->tint.a == 0x80);
    std::printf("organiser structure row: Special_Structures_Land pads, structure icons, unseen alpha ok\n");
}

void test_galactic_hud() {
    CHECK(planet_label_alpha(0, 0.5f) == 255.0f && planet_label_alpha(1, 0.0f) == 255.0f &&
          std::fabs(planet_label_alpha(1, 0.05f) - 127.5f) < 1e-3f && planet_label_alpha(1, 0.2f) == 0.0f &&
          planet_label_alpha(2, 0.9f) == 0.0f && std::fabs(planet_label_alpha(2, 0.95f) - 127.5f) < 1e-2f &&
          planet_label_alpha(2, 1.0f) == 255.0f && planet_label_alpha(3, 0.5f) == 0.0f);
    ComponentTable table;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kGalacticXml), "g.xml");
    table.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    for (const char* n : {"i_button_units.tga", "i_button_hologram.tga", "i_button_unit_frame.tga", "i_button_options.tga",
                          "i_reinforcement_button.tga"})
        atlas.add({n, 0, 0, 40, 40, true});
    atlas.add({"i_icon_conflict.tga", 0, 0, 12, 12, true});
    atlas.add({"planet_ring.tga", 0, 0, 64, 64, true});
    atlas.add({"i_icon_empire_hero.tga", 140, 40, 14, 14, true});
    atlas.add({"i_icon_rebel_hero.tga", 160, 40, 14, 14, true});
    atlas.add({"rebel_hero_ring.tga", 64, 0, 32, 32, true});
    atlas.add({"fleet_stacks_03.tga", 96, 0, 24, 12, true});
    atlas.add({"i_bar_fight_red.tga", 120, 0, 6, 10, true});
    atlas.add({"i_bar_fight_blue.tga", 126, 0, 6, 10, true});
    atlas.add({"i_bar_fight_flash.tga", 132, 0, 6, 10, true});
    for (const char* n : {"i_pip0.tga", "i_pip1.tga", "i_pip2.tga", "i_pa_weather_rain.tga", "i_pa_galactic_production_boost.tga",
                          "i_icon_build.tga", "i_icon_corrupted.tga", "i_icon_hero.tga", "cb0.tga", "cb1.tga", "cb2.tga"})
        atlas.add({n, 200, 200, 12, 12, true});
    auto raster = make_box_rasterizer();
    FontCache fonts(*raster);
    GalacticHud hud;
    hud.init(table, atlas, fonts);
    hud.resize(1024, 768);
    GalacticCameraController cam;
    std::vector<GalacticPlanetInfo> planets(3);
    for (size_t i = 0; i < planets.size(); ++i) {
        planets[i].planet = 100 + static_cast<uint32_t>(i);
        planets[i].position = {-200.0f + 200.0f * static_cast<float>(i), 0.0f, 0.0f};
        planets[i].name = U"Planet";
        planets[i].credits = 50;
    }
    planets[1].selected = true;
    planets[1].conflict = true;
    planets[2].visible = false;
    GalacticHudFrame f;
    CameraParams cp = cam.params(4.0f / 3.0f);
    f.view = make_view(cp, 1024, 768);
    f.planets = planets;
    f.credits = 12345;
    f.providers.build_options = [](uint32_t planet, std::vector<GalacticBuildOption>& out) {
        GalacticBuildOption o;
        o.type_index = static_cast<uint16_t>(planet);
        o.icon = "i_button_units.tga";
        out.push_back(o);
    };
    f.providers.build_queue = [](std::vector<HudQueueEntry>& out) {
        HudQueueEntry e;
        e.type_index = 7;
        e.location = 101;
        e.progress = 0.5f;
        out.push_back(e);
    };
    f.providers.fleets = [](uint32_t, std::vector<GalacticFleet>& out) {
        GalacticFleet fl;
        fl.fleet = 900;
        fl.units = {{901, "i_button_units.tga", 2, false}, {902, "i_button_units.tga", 1, false}};
        out.push_back(fl);
    };
    f.providers.objectives = [](std::vector<HudObjective>& out) {
        out.push_back({"TEXT_OBJ_1", U"Conquer Kuat and hold it for three days", HudObjective::State::Active});
        out.push_back({"TEXT_OBJ_2", U"Done", HudObjective::State::Complete});
    };
    hud.build(f);
    // FIXPASS_GALACTIC §4.2, capture C2: the advisor loop in Movie_galactic, bone at its bottom-left corner; nothing without a loop.
    {
        CHECK(!hud.stats().advisor_movie);
        const size_t before = hud.draw_list().total();
        GalacticHudFrame m = f;
        m.advisor.page = 30;
        TacticalHud tactical;
        tactical.init(table, atlas, fonts);
        tactical.resize(1024, 768);
        HudConstants constants;
        constants.cb_movie_color = {17, 45, 80, 192};
        constants.cb_movie_offset = {5.0f, 210.0f};
        m.advisor.commandbar_offset = {-5.0f, -10.0f};
        hud.set_constants(constants);
        tactical.set_constants(constants);
        hud.build(m);
        TacticalHudFrame battle;
        battle.advisor.page = 30;
        tactical.build(battle, {}, {});
        for (const HudDrawList* list : {&hud.draw_list(), &tactical.draw_list()}) {
            int movies = 0;
            for (uint32_t l = 0; l < kHudLayers; ++l)
                for (const HudQuad& q : list->items(l, HudList::Alpha))
                    if (q.page == 30) {
                        CHECK(q.color == constants.cb_movie_color);
                        ++movies;
                    }
            CHECK(movies == 1);
        }
        CHECK(hud.stats().advisor_movie && hud.draw_list().total() == before + 1);
        bool found = false;
        for (uint32_t l = 0; l < kHudLayers; ++l)
            for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha))
                if (q.page == 30)
                    found = std::fabs(q.max.x - q.min.x - 200.0f) < 1e-3f && std::fabs(q.max.y - q.min.y - 200.0f) < 1e-3f &&
                            std::fabs(q.min.x - (-0.5f * hud.canvas().width + 51.0f)) < 1e-3f &&
                            std::fabs(q.min.y - (-0.5f * hud.canvas().height + 288.0f)) < 1e-3f;
        CHECK(found);
        hud.build(f);
        CHECK(!hud.stats().advisor_movie);
    }
    const GalacticHudStats& s = hud.stats();
    std::printf("galactic: %u labels, %u icons, %u buttons, %u build, %u queue, %u fleet, %u objectives, %u hits\n", s.labels,
                s.label_icons, s.buttons, s.build_buttons, s.queue_entries, s.fleet_slots, s.objectives, s.hit_boxes);
    CHECK(s.labels == 2 && s.label_icons == 1 && s.build_buttons == 1 && s.queue_entries == 1 && s.fleet_slots == 2 &&
          s.objectives == 2 && s.battle_info == 0 && hud.selected_planet() == 1);
    const float objectives_h = s.objectives_max.y - s.objectives_min.y;
    CHECK(objectives_h > 0.0f && s.objectives_max.x > s.objectives_min.x);
    {  // #691 a battle-info line: counted in its own section
        GalacticHudFrame bi = f;
        bi.providers.objectives = [](std::vector<HudObjective>& out) {
            out.push_back({"", U"Bonus: +20% shields", HudObjective::State::Active, true});
            out.push_back({"TEXT_OBJ_1", U"Conquer Kuat and hold it for three days", HudObjective::State::Active});
            out.push_back({"TEXT_OBJ_2", U"Done", HudObjective::State::Complete});
        };
        hud.build(bi);
        CHECK(hud.stats().objectives == 3 && hud.stats().battle_info == 1);
        CHECK(hud.stats().objectives_max.y - hud.stats().objectives_min.y > objectives_h);
        hud.build(f);
        CHECK(hud.stats().battle_info == 0);
    }
    // ui4 t07 (HUD_GAPS §2.2): the encyclopedia subject of each pad - the build pad's and the queue hologram's type, the
    // organiser unit pads' units; nothing for the other components.
    {
        uint32_t build_types = 0, queue_types = 0, units = 0, other = 0;
        for (int32_t c = 0; c < static_cast<int32_t>(table.size()); ++c) {
            GalacticHud::PadSubject ps;
            if (!hud.pad_subject(c, ps)) continue;
            if (ps.object == 0 && ps.type == 7) ++queue_types;
            else if (ps.object == 0 && ps.type == planets[1].planet) ++build_types;
            else if (ps.object == 901 || ps.object == 902) ++units;
            else ++other;
        }
        CHECK(build_types == 1 && queue_types == 1 && units == 2 && other == 0);
        GalacticHud::PadSubject ps;
        CHECK(!hud.pad_subject(-1, ps));
    }
    // #1137: a build pad's pop-up shows the pad's price, the planet price (#1124: Space Station Level 2 at Coruscant 900
    // against Build_Cost_Credits 1200); a queue hologram has no price of its own.
    {
        GalacticHudFrame pf = f;
        pf.providers.build_options = [](uint32_t planet, std::vector<GalacticBuildOption>& out) {
            GalacticBuildOption o;
            o.type_index = static_cast<uint16_t>(planet);
            o.icon = "i_button_units.tga";
            o.cost = 900;
            o.base_cost = 1200;
            out.push_back(o);
        };
        hud.build(pf);
        int32_t pad_price = -2, queue_price = -2;
        for (int32_t c = 0; c < static_cast<int32_t>(table.size()); ++c) {
            GalacticHud::PadSubject ps;
            if (!hud.pad_subject(c, ps) || ps.object != 0) continue;
            (ps.type == 7 ? queue_price : pad_price) = ps.price;
        }
        CHECK(pad_price == 900 && queue_price == -1);
        hud.build(f);
    }
    // t49: g_planet_ring round every visible planet, at its atlas size, selected or not, fogged too; g_planet_value only with
    // the b_filters0 toggle on.
    {
        const uint32_t rings = hud.stats().planet_rings;
        CHECK(rings == 2 && hud.stats().planet_values == 0);
        bool sized = false;
        for (const HudQuad& q : hud.draw_list().items(0, HudList::Alpha))
            sized = sized || (std::fabs(q.max.x - q.min.x - 64.0f) < 1e-3f && std::fabs(q.max.y - q.min.y - 64.0f) < 1e-3f && q.color.a == 173);
        CHECK(sized);
        const int32_t filter = table.find("b_filters0");
        CHECK(filter >= 0);
        if (filter >= 0) {
            hud.buttons().state(static_cast<uint32_t>(filter)).selected = true;
            hud.build(f);
            CHECK(hud.stats().planet_values == 2 && hud.stats().planet_rings == 2);
            hud.buttons().state(static_cast<uint32_t>(filter)).selected = false;
            hud.build(f);
        }
    }
    // ui4 t03 / t10 (GALAXY_MAP_PRESENTATION §1.7): b_filters1 gates the level pip rows (one pip per level up to the max,
    // full owner colour below the level, half above), b_filters2 the weather / ability icons and a corrupted planet's
    // corruption icon, b_filters0 the "+N" value; no credit bar; the uncorrupted info icon, g_build and the corruption line
    // need no filter; g_enemy_hero (multiplayer) is never drawn.
    {
        std::vector<GalacticPlanetInfo> fp = planets;
        for (GalacticPlanetInfo& p : fp) {
            p.ground_level = 1;
            p.ground_max = 3;
            p.space_level = 0;
            p.space_max = 2;
            p.owner_color = {200, 100, 50, 255};
            p.weather_icon = "i_pa_weather_rain.tga";
            p.ability_icon = "i_pa_galactic_production_boost.tga";
            p.credits = 40;
            p.credit_level = 2;
        }
        fp[0].building = fp[0].corrupted = true;
        fp[0].corruption_icon = "i_icon_corrupted.tga";
        fp[1].corruption_icon = "i_icon_build.tga";  // the uncorrupted info icon
        fp[0].enemy_hero = 1;
        fp[0].corruption_text = U"Corrupting: 40%";
        GalacticHudFrame ff = f;
        ff.planets = fp;
        hud.build(ff);
        const uint32_t icons_off = hud.stats().label_icons;
        CHECK(hud.filter_bits() == 0 && hud.stats().level_pips == 0 && hud.stats().weather_icons == 0 && hud.stats().ability_icons == 0 &&
              hud.stats().credit_bars == 0 && hud.stats().corruption_texts == 1 && hud.stats().planet_values == 0);
        hud.build(f);
        CHECK(icons_off == hud.stats().label_icons + 2);  // g_build on planet 0, the info icon on planet 1
        const char* names[4] = {"b_filters0", "b_filters1", "b_filters2", "b_filters3"};
        for (const char* n : names) hud.buttons().state(static_cast<uint32_t>(table.find(n))).selected = true;
        hud.build(ff);
        CHECK(hud.filter_bits() == (kFilterCredit | kFilterBaseLevel | kFilterAbilityWeather | kFilterHero));
        CHECK(hud.stats().level_pips == 10 && hud.stats().weather_icons == 2 && hud.stats().ability_icons == 2 &&
              hud.stats().credit_bars == 0 && hud.stats().planet_values == 2 && hud.stats().label_icons == icons_off + 1);
        uint32_t full = 0, half = 0;
        for (const HudQuad& q : hud.draw_list().items(0, HudList::Alpha)) {
            if (q.color.r == 200 && q.color.g == 100 && q.color.b == 50) ++full;
            if (q.color.r == 100 && q.color.g == 50 && q.color.b == 25) ++half;
        }
        CHECK(full >= 2 && half == 8);  // per planet: ground pip 0 full, 1-2 half; space pips 0-1 half
        for (const char* n : names) hud.buttons().state(static_cast<uint32_t>(table.find(n))).selected = false;
        hud.build(f);
    }
    // [port: Gabriel, original screenshot] resource texts: "Day: 1" (TEXT_CYCLES), "Tech: 3" (TEXT_TECH), credits and income
    // with thousands separators; minimap blips for the visible planets and the camera footprint.
    {
        TextDatabase td;
        td.add("TEXT_CYCLES", u"Day");
        td.add("TEXT_TECH", u"Tech:");
        GalacticHud h2;
        h2.init(table, atlas, fonts, &td);
        h2.resize(1024, 768);
        GalacticHudFrame g = f;
        g.credits = 13000;
        g.income = 1668;
        g.day = 1;
        g.tech = 3;
        h2.build(g);
        auto text_of = [&](const char* n) {
            const ButtonRuntime* r = h2.buttons().find_state(static_cast<uint32_t>(table.find(n)));
            return r ? r->text : std::u32string();
        };
        // Credit amounts carry the credits symbol ('$' in the EmpireAtWar fonts).
        CHECK(text_of("Text_Credits") == U"$ 13,000" && text_of("Text_Day_Credits") == U"$ 1,668");
        CHECK(text_of("Text_Day_Counter") == U"Day: 1" && text_of("Text_Tech_Level") == U"Tech: 3");
        {  // #75 t04 [port]: the resource row keeps "Tech: n" clear of the population text and the credits clear of the
           // population icon, narrowing a line that would reach the next item (at most to half); a row that fits is unchanged.
            const GalacticResourceRowFit fits = galactic_resource_row_fit(-446.0f, 40.0f, -328.0f, 50.0f, -297.0f, -223.0f, 60.0f, 4.0f);
            CHECK(fits.tech == 1.0f && fits.credits == 1.0f);
            // tech from -446, 60 wide; pop text ends at -328, 50 wide (left edge -378): room for 68 - 4 = 64 -> fits.
            CHECK(galactic_resource_row_fit(-446.0f, 60.0f, -328.0f, 50.0f, -297.0f, -223.0f, 60.0f, 4.0f).tech == 1.0f);
            // 80 wide: narrowed to 64 / 80.
            const GalacticResourceRowFit tight = galactic_resource_row_fit(-446.0f, 80.0f, -328.0f, 50.0f, -297.0f, -223.0f, 90.0f, 4.0f);
            CHECK(std::fabs(tight.tech - 64.0f / 80.0f) < 1e-5f);
            // credits end at -223, 90 wide (left edge -313) past the icon's right edge -297: room for 74 - 4 = 70.
            CHECK(std::fabs(tight.credits - 70.0f / 90.0f) < 1e-5f);
            // never below half.
            CHECK(galactic_resource_row_fit(-446.0f, 400.0f, -328.0f, 50.0f, -297.0f, -223.0f, 600.0f, 4.0f).tech == 0.5f);
        }
        CHECK(h2.stats().radar_blips == 2 && h2.stats().radar_view);
        std::vector<GalacticPlanetInfo> wide_planets(g.planets.begin(), g.planets.end());
        wide_planets[0].position = {1500.0f, 0.0f, 0.0f};
        wide_planets[1].position = {-500.0f, 0.0f, 0.0f};
        {  // #575 (0x3d1260): retail's fixed +-380 x +-460 extent, whatever the planets' spread, for the blips and the click
            const GalacticRadarFit fx = galactic_radar_fit(g.planets);
            CHECK(fx.half_x == 380.0f && fx.half_y == 460.0f);
            const Vec2f on = fx.to_canvas({10.0f, 20.0f}, {200.0f, 100.0f}, 190.0f, -230.0f);
            CHECK(on.x == 60.0f && on.y == -5.0f);  // half the half-width right, half the half-height down
            HudAction a;
            CHECK(galactic_radar_click(fx, {0.0f, 0.0f}, {200.0f, 200.0f}, {50.0f, -100.0f}, 7, "radar_galactic", Button::Left, a) &&
                  a.kind() == HudAction::Kind::RadarCameraJump && a.as<hud_act::RadarCameraJump>()->x == 190.0f &&
                  a.as<hud_act::RadarCameraJump>()->y == -460.0f);
            CHECK(!galactic_radar_click(GalacticRadarFit{}, {0.0f, 0.0f}, {200.0f, 200.0f}, {50.0f, -100.0f}, 7, "radar_galactic",
                                        Button::Left, a));  // no planets: no mapping
            // [port] Without an inset scale, centre the wider galaxy on the planets' box and widen in the 380 : 460
            // shape until every planet is inside 95% of the round radar, so every planet keeps its blip.
            const GalacticRadarFit wide = galactic_radar_fit(wide_planets);
            CHECK(wide.center.x == 500.0f && wide.center.y == 0.0f && std::fabs(wide.half_x - 1000.0f / 0.95f) < 1e-2f &&
                  std::fabs(wide.half_y / wide.half_x - 460.0f / 380.0f) < 1e-5f && wide.shows(1500.0f, 0.0f) && wide.shows(-500.0f, 0.0f));
            const GalacticRadarFit small_inset{1500.0f, 1600.0f};
            CHECK(galactic_radar_fit(g.planets, small_inset).half_x == fx.half_x);
            CHECK(galactic_radar_fit(wide_planets, small_inset).half_x == wide.half_x);  // outside the 95% rim
            const Vec2f mid = wide.to_canvas({10.0f, 20.0f}, {200.0f, 100.0f}, 500.0f, 0.0f);
            CHECK(mid.x == 10.0f && mid.y == 20.0f);  // the box centre at the radar's centre
            const Vec2f back = wide.to_world({10.0f, 20.0f}, {200.0f, 100.0f}, wide.to_canvas({10.0f, 20.0f}, {200.0f, 100.0f}, 1200.0f, -300.0f));
            CHECK(std::fabs(back.x - 1200.0f) < 1e-2f && std::fabs(back.y + 300.0f) < 1e-2f);
            GalacticHudFrame far = g;
            far.planets = wide_planets;
            h2.build(far);
            CHECK(h2.stats().radar_blips == 2);
            h2.build(g);
        }
        {  // #1048 (g_radar_blip 0x346a10 [H]): a click on a blip names its planet in the jump; on empty radar, none
            const ComponentPlacement& rp = h2.layout().placement(static_cast<uint32_t>(table.find("radar_galactic")));
            const Vec2f rsize = rp.size.x > 0 ? rp.size : Vec2f{175.0f, 175.0f};
            const Vec2f rat = rp.size.x > 0 ? rp.rect_center : rp.center;
            const GalacticRadarFit fx = galactic_radar_fit(g.planets);
            auto click_at = [](GalacticHud& target, Vec2f cv) {
                const Vec2f px = target.canvas().canvas_to_pixel(cv.x, cv.y);
                const auto x = static_cast<int32_t>(px.x), y = static_cast<int32_t>(px.y);
                RoutedInput ri;
                ri.hover_component = target.hit_test(x, y);
                ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, ri.hover_component, x, y},
                          {HudPointerEvent::Kind::Release, Button::Left, ri.hover_component, x, y},
                          {HudPointerEvent::Kind::Click, Button::Left, ri.hover_component, x, y}};
                std::vector<commands::EventData> cmds;
                std::vector<HudAction> acts;
                target.update_input(ri, false, false, 5.0, cmds, &acts);
                const hud_act::RadarCameraJump* j = acts.size() == 1 ? acts[0].as<hud_act::RadarCameraJump>() : nullptr;
                return j ? std::optional<hud_act::RadarCameraJump>(*j) : std::nullopt;
            };
            const GalacticPlanetInfo& p0 = g.planets[0];
            const auto on = click_at(h2, fx.to_canvas(rat, rsize, p0.position.x, p0.position.y));
            CHECK(on && on->planet == p0.planet);
            // a corner of the radar, away from both blips
            const auto off = click_at(h2, {rat.x - 0.45f * rsize.x, rat.y + 0.45f * rsize.y});
            CHECK(off && off->planet == 0);

            // TR's Size maps +/-380 by +/-460 about the bone. The larger mesh still
            // takes clicks, including on planets beyond that central rectangle.
            ComponentTable compact;
            const auto xml = data::XmlDocument::parse(R"(<CommandBarComponents>
                <CommandBarComponent Name="i_main_commandbar"><Type>Shell</Type></CommandBarComponent>
                <CommandBarComponent Name="radar_galactic"><Type>Button</Type><Size>43 55</Size></CommandBarComponent>
                </CommandBarComponents>)", "radar.xml");
            compact.parse(xml.root());
            GalacticHud inset;
            inset.init(compact, atlas, fonts);
            ShellBone bone;
            bone.name = "radar_galactic";
            bone.half_size = {98.0f, 98.0f};
            bone.rect_center = {3.0f, -2.0f};
            inset.layout().set_shell_bones(static_cast<uint32_t>(compact.find("i_main_commandbar")), {bone});
            inset.resize(1024, 768);
            GalacticHudFrame expanded = g;
            expanded.shells_loaded = true;
            auto outer = wide_planets;
            outer[0].position = {1140.0f, 460.0f, 0.0f};
            outer[1].position = {0.0f, 0.0f, 0.0f};
            expanded.planets = outer;
            inset.build(expanded);
            const Vec2f origin = inset.layout().placement(static_cast<uint32_t>(compact.find("radar_galactic"))).center;
            const auto edge = click_at(inset, {origin.x + 64.5f, origin.y + 27.5f});
            CHECK(edge && edge->planet == outer[0].planet);
            CHECK(edge && std::fabs(edge->x - 1140.0f) < 0.1f && std::fabs(edge->y - 460.0f) < 0.1f);
            const auto core = click_at(inset, origin);
            CHECK(core && core->planet == outer[1].planet);
            h2.build(g);
        }
        // Playtest: an opaque radar rectangle on layer 0 (under the shells) so the world (trade routes) never shows
        // through the radar box; drawn even with no planets.
        {
            const auto op = h2.draw_list().items(0, HudList::Opaque);
            bool box = false;
            for (const HudQuad& q : op)
                box = box || (q.color.a == 255 && std::fabs((q.max.x - q.min.x) - 175.0f) < 0.01f &&
                              std::fabs((q.max.y - q.min.y) - 175.0f) < 0.01f && q.page == kHudPageWhite);
            CHECK(h2.stats().radar_backdrop && box);
            GalacticHudFrame empty = g;
            empty.planets = {};
            h2.build(empty);
            CHECK(h2.stats().radar_backdrop && h2.stats().radar_blips == 0 && h2.draw_list().items(0, HudList::Opaque).size() == 1);
            GalacticHudFrame skinned = g;
            skinned.shells_loaded = true;
            h2.build(skinned);
            CHECK(h2.stats().radar_backdrop);  // other shells do not supply a radar
            TextureAtlas radar_atlas = atlas;
            GalacticHud with_bar;
            with_bar.init(table, radar_atlas, fonts, &td);
            ShellBone radar;
            radar.name = "radar_galactic";
            with_bar.layout().set_shell_bones(static_cast<uint32_t>(table.find("i_main_commandbar")), {radar});
            with_bar.resize(1024, 768);
            with_bar.build(skinned);
            CHECK(!with_bar.stats().radar_backdrop && with_bar.draw_list().items(0, HudList::Opaque).empty());
            CHECK(with_bar.stats().radar_blips > 0 && with_bar.stats().radar_view);
            // #1599: a wide galaxy on a loaded radar without a viewport sprite.
            // Retail leaves the faceplate and blips visible without a drawn box.
            skinned.planets = wide_planets;
            with_bar.build(skinned);
            CHECK(with_bar.stats().radar_blips == 2 && !with_bar.stats().radar_backdrop);
            CHECK(!with_bar.stats().radar_view);
            radar_atlas.add({"i_radar_view.tga", 0, 0, 75, 75, true});
            with_bar.build(skinned);
            CHECK(with_bar.stats().radar_view);
            h2.build(g);
        }
        // Day pips (HUD_GAPS §4): hidden without a cycle fraction; 10 pips, 0..k blue, pip k flashing.
        {
            CHECK(h2.stats().day_pips == 0);
            GalacticHudFrame d = g;
            d.cycle_fraction = 0.35f;
            h2.build(d);
            std::printf("day pips: %u (%u lit)\n", h2.stats().day_pips, h2.stats().day_pips_lit);
            CHECK(h2.stats().day_pips == 10 && h2.stats().day_pips_lit == 4);
            auto count_u = [&](float u0) {
                uint32_t n = 0;
                for (uint32_t l = 0; l < 13; ++l)
                    for (const HudQuad& q : h2.draw_list().items(l, HudList::Alpha))
                        if (std::fabs(q.uv0.x - u0 / 256.0f) < 1e-4f && std::fabs(q.max.x - q.min.x - 6.0f) < 0.01f) ++n;
                return n;
            };
            CHECK(count_u(126) == 3 && count_u(132) == 1 && count_u(120) == 6);
            d.day_pip_flash = false;
            d.cycle_fraction = 1.5f;  // clamps to the last pip
            h2.build(d);
            CHECK(h2.stats().day_pips_lit == 10 && count_u(132) == 0 && count_u(126) == 10);
            CHECK(h2.stats().day_pip_anchor == GalacticHudStats::DayPipAnchor::Fallback);
            // HUD_GAPS §4.2: first pip on fight_bar_g of i_main_commandbar; with the advanced planet map open on day_clock
            // of map_shell (bones from the real i_galactic_controls.alo / planetary_mode.alo).
            GalacticHud h3;
            h3.init(table, atlas, fonts, &td);
            const auto bar = static_cast<uint32_t>(table.find("i_main_commandbar"));
            const auto map = static_cast<uint32_t>(table.find("map_shell"));
            CHECK(table.find("map_shell") >= 0);
            ShellBone fb;
            fb.name = "fight_bar_g";
            fb.x = 143.0f;
            fb.y = 236.0f;
            ShellBone dc;
            dc.name = "day_clock";
            dc.x = -395.0108f;
            dc.y = -163.0f;
            h3.layout().set_shell_bones(bar, {fb});
            h3.resize(1024, 768);
            d.cycle_fraction = 0.35f;
            auto origin_of = [&](uint32_t shell, const ShellBone& b) {
                const Vec2f o = h3.layout().shell_offset(shell);
                const Vec2f px = h3.canvas().canvas_to_pixel(b.x + o.x, b.y + o.y);
                return h3.canvas().pixel_to_canvas(std::floor(px.x) + 0.5f, std::floor(px.y) + 0.5f);
            };
            auto near2 = [](Vec2f a, Vec2f b) { return std::fabs(a.x - b.x) < 1e-3f && std::fabs(a.y - b.y) < 1e-3f; };
            h3.build(d);
            CHECK(h3.stats().day_pip_anchor == GalacticHudStats::DayPipAnchor::FightBar &&
                  near2(h3.stats().day_pip_origin, origin_of(bar, fb)) && h3.stats().day_pips == 10);
            d.advanced_map_open = true;  // map_shell bones not loaded: [port] stays on fight_bar_g
            h3.build(d);
            CHECK(h3.stats().day_pip_anchor == GalacticHudStats::DayPipAnchor::FightBar);
            h3.layout().set_shell_bones(map, {dc});
            h3.resize(1024, 768);
            h3.build(d);
            const Vec2f mo = origin_of(map, dc);
            std::printf("day pips on day_clock at (%.1f, %.1f)\n", static_cast<double>(mo.x), static_cast<double>(mo.y));
            CHECK(h3.stats().day_pip_anchor == GalacticHudStats::DayPipAnchor::DayClock &&
                  near2(h3.stats().day_pip_origin, mo) && h3.stats().day_pips == 10 && h3.stats().day_pips_lit == 4);
            // The pips run left to right from day_clock, one pip width (6) apart.
            float minx = 1e9f, maxx = -1e9f;
            for (uint32_t l = 0; l < 13; ++l)
                for (const HudQuad& q : h3.draw_list().items(l, HudList::Alpha))
                    if (std::fabs(q.max.x - q.min.x - 6.0f) < 0.01f && std::fabs(q.max.y - q.min.y - 10.0f) < 0.01f) {
                        minx = std::min(minx, 0.5f * (q.min.x + q.max.x));
                        maxx = std::max(maxx, 0.5f * (q.min.x + q.max.x));
                    }
            CHECK(std::fabs(maxx - minx - 54.0f) < 0.01f);
            d.advanced_map_open = false;
            h3.build(d);
            CHECK(h3.stats().day_pip_anchor == GalacticHudStats::DayPipAnchor::FightBar);
            h2.build(g);
        }
        // Organiser visibility follows organize_open alone (no selected planet: still shown).
        std::vector<GalacticPlanetInfo> none = planets;
        for (GalacticPlanetInfo& p : none) p.selected = false;
        g.planets = none;
        h2.build(g);
        CHECK(h2.selected_planet() < 0);
        // OI 2026-10-28: planet icons (garrison inside, fleet stacks under the name); none on a
        // fogged planet, whose label stays.
        std::vector<GalacticPlanetInfo> icons = planets;
        for (size_t i = 0; i < 2; ++i) {
            icons[i].garrison_icon = "i_button_units.tga";
            icons[i].stacks = {{1, {}, 3, false, false}, {0, "i_button_units.tga", 1, false, false}};
        }
        icons[1].fogged = true;
        g.planets = icons;
        h2.build(g);
        CHECK(h2.stats().labels == 2 && h2.stats().garrison_icons == 1 &&
              h2.stats().stack_icons == 2);
        bool stack3 = false;
        for (const HudQuad& q : h2.draw_list().items(0, HudList::Alpha)) {  // by size: 3-stack 24 x 12 at Scale 1
            const float w = q.max.x - q.min.x, h = q.max.y - q.min.y;
            stack3 = stack3 || (std::fabs(w - 24.0f) < 0.01f && std::fabs(h - 12.0f) < 0.01f);
        }
        CHECK(stack3);
        // §1.5 / §1.7: one medal per faction with a hero the host reports (it applies the visibility gates; the HUD adds no
        // fog gate of its own).
        const uint32_t no_medal = h2.stats().label_icons;
        icons[0].hero_rebel = icons[0].hero_empire = true;
        icons[1].hero_empire = true;
        g.planets = icons;
        h2.build(g);
        CHECK(h2.stats().label_icons == no_medal + 3);
        size_t medals = 0;
        for (const HudQuad& q : h2.draw_list().items(0, HudList::Alpha))
            if (std::fabs(q.max.x - q.min.x - 14.0f) < 0.01f && std::fabs(q.max.y - q.min.y - 14.0f) < 0.01f) ++medals;
        CHECK(medals == 3);
        // #468 (0x3ec380): simplified colours draw g_hero "you" and g_enemy_hero instead of the faction medals.
        icons[0].hero_you = true;
        icons[1].enemy_hero = 1;
        g.planets = icons;
        h2.build(g);
        CHECK(h2.stats().label_icons == no_medal + 3);  // the faction medals: you / enemy are not drawn
        g.simplified_colors = true;
        h2.build(g);
        CHECK(h2.stats().label_icons == no_medal + 2);  // you on planet 0, enemy on planet 1; no faction medal
        icons[0].hero_you = false;
        icons[1].enemy_hero = -1;
        g.planets = icons;
        h2.build(g);
        CHECK(h2.stats().label_icons == no_medal);
        g.simplified_colors = false;
    }
    // Zoomed out (state 1 at z = 0.2): no labels.
    GalacticHudFrame f2 = f;
    f2.zoom_state = 1;
    f2.zoom = 0.2f;
    hud.build(f2);
    CHECK(hud.stats().labels == 0);
    hud.build(f);
    // Clicks: build pad -> Production(type 101, planet 101); queue -> cancel; fleet slot -> GalacticSelect; option -> Button.
    auto click_component = [&](std::string_view name, std::vector<commands::EventData>& cmds, std::vector<HudAction>& acts) {
        const int32_t ci = table.find(name);
        const HudHitBox* hb = nullptr;
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == ci) hb = &h;
        CHECK(hb != nullptr);
        if (!hb) return;
        const Vec2f px = hud.canvas().canvas_to_pixel(0.5f * (hb->min.x + hb->max.x), 0.5f * (hb->min.y + hb->max.y));
        CHECK(hud.hit_test(static_cast<int32_t>(px.x), static_cast<int32_t>(px.y)) == ci);
        RoutedInput ri;
        ri.hover_component = ci;
        ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, ci, 0, 0}, {HudPointerEvent::Kind::Release, Button::Left, ci, 0, 0},
                  {HudPointerEvent::Kind::Click, Button::Left, ci, 0, 0}};
        hud.update_input(ri, false, false, 1.0, cmds, &acts);
    };
    std::vector<commands::EventData> cmds;
    std::vector<HudAction> acts;
    click_component("b_Create_00", cmds, acts);
    CHECK(cmds.size() == 1 && cmds[0] == commands::ev::production(101, 101));
    {  // #138: the queue click is CommandBarClass::Cancel_Production: GUI_Cancel_SFX once (legacy docs/re/UI.md §3.6)
        std::vector<std::string> sfx;
        hud.set_sfx_hook([&sfx](std::string_view e, int32_t) { sfx.emplace_back(e); });
        click_component("queue00", cmds, acts);
        CHECK(cmds.size() == 2 && cmds[1] == commands::ev::production(7, 101, true));
        CHECK(std::count(sfx.begin(), sfx.end(), std::string("GUI_Cancel_SFX")) == 1);
        hud.set_sfx_hook({});
    }
    click_component("q1_0002", cmds, acts);
    CHECK(acts.size() == 1 && acts[0].kind() == HudAction::Kind::GalacticSelect &&
          acts[0].as<hud_act::GalacticSelect>()->ids == std::vector<uint32_t>{902});
    // GALACTIC_DIALOGS §5.4: planet_info has no fallback spot (the yellow rectangle); it shows on its shell bone only.
    {
        const int32_t pi = table.find("planet_info");
        bool any = false;
        for (const HudHitBox& h : hud.hit_boxes()) any = any || h.component == pi;
        CHECK(!any);
        const auto ms = static_cast<uint32_t>(table.find("i_main_commandbar"));  // any active shell bone (§5.4: not a fallback)
        ShellBone pb;
        pb.name = "planet_info";
        pb.x = 300.0f;
        pb.half_size = {50.0f, 11.0f};
        hud.layout().set_shell_bones(ms, {pb});
        hud.layout().set_shell_active(ms, true);
        hud.build(f);
    }
    click_component("planet_info", cmds, acts);
    CHECK(acts.size() == 2 && acts[1].kind() == HudAction::Kind::PlanetInfo && acts[1].as<hud_act::PlanetInfo>()->planet == 101);
    // ui4 t04 (GALACTIC_PLANET_MAP): the planet map. map_shell's bones (planetary_mode.alo); the command bar and organiser
    // shells hide; pads sit over map_window at the marker position; an orbit stack dropped on the map lands its unit, a
    // landed unit dropped on an orbit stack launches it into a new fleet.
    {
        auto state = [&](const char* n) { return hud.buttons().find_state(static_cast<uint32_t>(table.find(n))); };
        auto has_hit = [&](const char* n) {
            for (const HudHitBox& h : hud.hit_boxes())
                if (h.component == table.find(n)) return true;
            return false;
        };
        const auto ms = static_cast<uint32_t>(table.find("map_shell"));
        auto bone = [](const char* n, float x, float y) {
            ShellBone b;
            b.name = n;
            b.x = x;
            b.y = y;
            return b;
        };
        hud.layout().set_shell_bones(ms, {bone("map_window", 92.0f, 7.0f), bone("land_fleet_00", -459.0f, 255.0f),
                                          bone("unit_pad00", 0.0f, 0.0f), bone("back_button", 164.0f, -360.0f),
                                          bone("unit_cap_number", -295.0f, -71.0f)});
        hud.resize(1024, 768);
        GalacticHudFrame m = f;
        m.advanced_map_open = true;
        m.planet_map.planet = 101;
        m.planet_map.units = 3;
        m.planet_map.unit_cap = 10;
        GalacticMapPad up;
        up.unit_pad = true;
        up.uv = {0.75f, 0.25f};
        up.object = 555;
        up.marker = 4;
        up.icon = "i_button_units.tga";
        GalacticMapPad up1;  // an empty unit pad (marker 11)
        up1.unit_pad = true;
        up1.index = 1;
        up1.uv = {0.9f, 0.1f};
        up1.marker = 11;
        GalacticMapPad bp;  // an In-base structure 901 on marker 3
        bp.uv = {0.5f, 0.5f};
        bp.tag = 1;
        bp.object = 901;
        bp.marker = 3;
        bp.shield = 0.25f;
        bp.alt = 1;  // §4.2: the build-pad alternate, whatever the player's faction
        GalacticMapPad bp1;  // a free In-base pad (marker 9)
        bp1.index = 1;
        bp1.uv = {0.25f, 0.75f};
        bp1.tag = 1;
        bp1.marker = 9;
        GalacticMapPad sp;  // an empty Specific pad (§4.6, #1024): no blank, no icon
        sp.index = 2;
        sp.uv = {0.4f, 0.6f};
        sp.tag = 3;
        sp.blank = false;
        sp.marker = 12;
        m.planet_map.pads = {up, up1, bp, bp1, sp};
        m.planet_map.orbit = {{777, 50, 2, "i_button_units.tga"}};
        hud.build(m);
        CHECK(hud.stats().planet_map && hud.stats().map_pads == 5 && hud.stats().map_stacks == 1 && hud.stats().map_shields == 1);
        // #1024: the Specific pad draws no blank; build_pad00..32 never fall back to their pulse frames as the icon.
        CHECK(state("build_pad02")->no_blank && state("build_pad02")->no_data_icon && state("build_pad02")->disabled);
        CHECK(!state("build_pad01")->no_blank && state("build_pad01")->no_data_icon && !state("unit_pad01")->no_data_icon);
        bool bar_off = false, map_on = false;
        for (const GalacticShellVisibility& v : hud.shell_visibility()) {
            bar_off = bar_off || (v.component == static_cast<uint32_t>(table.find("i_main_commandbar")) && !v.visible);
            map_on = map_on || (v.component == ms && v.visible);
        }
        CHECK(bar_off && map_on && !has_hit("b_Create_00") && !has_hit("queue00") && hud.stats().labels == 0);
        // §4.3: map_window's centre + (320 (2 x 0.75 - 1), 320 (2 x 0.25 - 1)) = + (160, -160).
        Vec2f pad_at{-1e9f, -1e9f};
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == table.find("unit_pad00")) pad_at = {0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y)};
        const ComponentPlacement& wp = hud.layout().placement(static_cast<uint32_t>(table.find("map_window")));
        CHECK(wp.from_bone && std::fabs(pad_at.x - wp.center.x - 160.0f) < 1e-3f && std::fabs(pad_at.y - wp.center.y + 160.0f) < 1e-3f);
        const ButtonRuntime* uc = state("unit_cap_number");
        CHECK(uc && uc->text == U"3/10" && state("land_fleet_00")->text == U"2" && !state("build_pad00")->hidden &&
              state("build_pad00")->alt == 1);
        auto map_drag = [&](const char* from, const char* to) {
            const int32_t fc = table.find(from), tc = table.find(to);
            Vec2f a{}, b{};
            for (const HudHitBox& h : hud.hit_boxes()) {
                if (h.component == fc) a = hud.canvas().canvas_to_pixel(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y));
                if (h.component == tc) b = hud.canvas().canvas_to_pixel(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y));
            }
            std::vector<commands::EventData> out;
            RoutedInput r;
            r.world.mouse_x = static_cast<int32_t>(a.x);
            r.world.mouse_y = static_cast<int32_t>(a.y);
            r.hover_component = fc;
            r.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
            r.hud = {{HudPointerEvent::Kind::Press, Button::Left, fc, r.world.mouse_x, r.world.mouse_y}};
            hud.update_input(r, false, false, 1.0, out);
            r.hud.clear();
            r.world.mouse_x = static_cast<int32_t>(b.x);
            r.world.mouse_y = static_cast<int32_t>(b.y);
            r.hover_component = tc;
            hud.update_input(r, false, false, 1.1, out);
            const bool valid = hud.drag().active && hud.drag().valid;
            r.owner = {};
            r.hud = {{HudPointerEvent::Kind::Release, Button::Left, tc, r.world.mouse_x, r.world.mouse_y}};
            hud.update_input(r, false, false, 1.2, out);
            CHECK(valid == !out.empty());
            hud.build(m);
            return out;
        };
        // #1001 (§4.6): mid-drag, the valid drop pads pulse (their Icon_Alternate frames in the blank's place) and are
        // enabled; the other group is disabled. The drag then ends on its own pad (no drop) and the pulse stops.
        auto mid_drag = [&](const char* from, const char* over) {
            const int32_t fc = table.find(from), tc = table.find(over);
            Vec2f a{}, b{};
            for (const HudHitBox& h : hud.hit_boxes()) {
                if (h.component == fc) a = hud.canvas().canvas_to_pixel(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y));
                if (h.component == tc) b = hud.canvas().canvas_to_pixel(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y));
            }
            std::vector<commands::EventData> out;
            RoutedInput r;
            r.world.mouse_x = static_cast<int32_t>(a.x);
            r.world.mouse_y = static_cast<int32_t>(a.y);
            r.hover_component = fc;
            r.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
            r.hud = {{HudPointerEvent::Kind::Press, Button::Left, fc, r.world.mouse_x, r.world.mouse_y}};
            hud.update_input(r, false, false, 1.0, out);
            r.hud.clear();
            r.world.mouse_x = static_cast<int32_t>(b.x);
            r.world.mouse_y = static_cast<int32_t>(b.y);
            r.hover_component = tc;
            hud.update_input(r, false, false, 1.1, out);
            hud.build(m);
            const uint32_t pulses = hud.stats().map_pulses;
            const bool unit_on = !state("unit_pad00")->disabled || !state("unit_pad01")->disabled;
            const bool build_on = !state("build_pad01")->disabled;
            r.world.mouse_x = static_cast<int32_t>(a.x);
            r.world.mouse_y = static_cast<int32_t>(a.y);
            r.hover_component = fc;
            r.owner = {};
            r.hud = {{HudPointerEvent::Kind::Release, Button::Left, fc, r.world.mouse_x, r.world.mouse_y}};
            hud.update_input(r, false, false, 1.2, out);
            hud.build(m);
            CHECK(out.empty() && hud.stats().map_pulses == 0);
            return std::tuple{pulses, unit_on, build_on};
        };
        {
            // An orbit stack: both unit pads pulse (empty unit_pad01 enabled), build_pad01 (a free In pad) disabled.
            const auto [pulses, unit_on, build_on] = mid_drag("land_fleet_00", "map_window");
            CHECK(pulses == 2 && unit_on && !build_on);
            // The In-base structure on build_pad00 (held over a unit pad): the other tag-1 pad (build_pad01) pulses, not
            // the Specific build_pad02; the unit pads are disabled.
            const auto [bpulses, bunit_on, bbuild_on] = mid_drag("build_pad00", "unit_pad01");
            CHECK(bpulses == 1 && !bunit_on && bbuild_on);
        }
        std::vector<commands::EventData> o = map_drag("land_fleet_00", "map_window");
        CHECK(o.size() == 1 && o[0] == commands::fleet_management_event(commands::kFleetLand, 101, 50, 777));
        // §6.2 rule 2: the unit is given the pad's marker and lands; the pad's occupant goes to orbit as a new fleet
        // and forgets its marker.
        const commands::EventData launch555 = commands::fleet_management_event(commands::kFleetMoveNew, 101, commands::kNoObject, 555, 101);
        o = map_drag("land_fleet_00", "unit_pad00");
        CHECK(o.size() == 4 && o[0] == commands::ev::set_marker_id(777, 4) &&
              o[1] == commands::fleet_management_event(commands::kFleetLand, 101, 50, 777) && o[2] == launch555 &&
              o[3] == commands::ev::set_marker_id(555, -1));
        o = map_drag("unit_pad00", "land_fleet_00");  // rule 4
        CHECK(o.size() == 2 && o[0] == launch555 && o[1] == commands::ev::set_marker_id(555, -1));
        o = map_drag("unit_pad00", "unit_pad01");  // rule 3: an empty pad just takes the unit
        CHECK(o.size() == 1 && o[0] == commands::ev::set_marker_id(555, 11));
        o = map_drag("build_pad00", "build_pad01");  // rule 5: In-base structures move between tag-1 pads
        CHECK(o.size() == 1 && o[0] == commands::ev::set_marker_id(901, 9));
        o = map_drag("build_pad00", "unit_pad01");  // a structure never goes onto a unit pad
        CHECK(o.empty());
        m.planet_map.surface_full = true;  // §5: the stacks are disabled, no drag
        hud.build(m);
        CHECK(!hud.draggable(table.find("land_fleet_00")) && hud.draggable(table.find("unit_pad00")));
        m.planet_map.foreign = true;  // §1.1 foreign view: nothing drags
        hud.build(m);
        CHECK(!hud.draggable(table.find("unit_pad00")));
        hud.layout().set_shell_bones(ms, {});
        hud.resize(1024, 768);
        hud.build(f);
        CHECK(!hud.stats().planet_map && state("unit_pad00")->hidden);
        CHECK(!state("land_fleet_00")->disabled);  // closing after a full surface leaves the organiser's pads usable
    }
    click_component("b_option_g", cmds, acts);
    CHECK(acts.size() == 3 && acts[2].kind() == HudAction::Kind::Button && acts[2].component_name == "b_option_g" &&
          acts[2].as<hud_act::ButtonPress>()->id == CommandButton::OptionsMenu);
    // Production-disabled options (story DISABLE_BUILDABLE, REMAINING_GAPS §1.5; GALACTIC_DIALOGS §5.1.1): listed greyed,
    // clicks swallowed.
    GalacticHudFrame f3 = f;
    f3.providers.build_options = [](uint32_t, std::vector<GalacticBuildOption>& out) {
        GalacticBuildOption o;
        o.type_index = 40;
        o.icon = "i_button_units.tga";
        o.production_disabled = true;
        out.push_back(o);
        o.type_index = 41;
        o.production_disabled = false;
        out.push_back(o);
    };
    hud.build(f3);
    CHECK(hud.stats().build_buttons == 2);
    cmds.clear();
    click_component("b_Create_00", cmds, acts);  // greyed: swallowed
    click_component("b_Create_02", cmds, acts);  // GUI_Row != 0: the upper row, every other pad
    CHECK(cmds.size() == 1 && cmds[0] == commands::ev::production(41, 101));
    // ui4 t12 (GALACTIC_DIALOGS §5.1.1): only the current tab's options (land at the start); GUI_Row 0 fills the odd pads
    // (lower row), other rows the even pads (upper row), each from the left; a full row drops the rest. b_space_tab /
    // b_planet_tab switch the tab (GUI_Dial_Switch_SFX on a change only); the pads take the tab's Blank texture; an
    // inaccessible surface forces the space tab and disables b_planet_tab.
    {
        std::vector<std::string> sfx;
        hud.set_sfx_hook([&sfx](std::string_view e, int32_t) { sfx.emplace_back(e); });
        GalacticHudFrame f4 = f;
        f4.providers.build_options = [](uint32_t, std::vector<GalacticBuildOption>& out) {
            GalacticBuildOption o;
            o.icon = "i_button_units.tga";
            o.type_index = 50;  // unit (GUI_Row 1)
            out.push_back(o);
            o.type_index = 51;  // structure (GUI_Row 0)
            o.row = 0;
            out.push_back(o);
            o.type_index = 52;
            o.row = 1;
            out.push_back(o);
            o.type_index = 53;
            out.push_back(o);
            o.type_index = 54;  // the upper row has three pads here: dropped
            out.push_back(o);
            o.type_index = 55;  // a space-tab option
            o.space = true;
            out.push_back(o);
        };
        hud.build(f4);
        CHECK(!hud.build_space_tab() && hud.stats().build_buttons == 4);
        cmds.clear();
        for (const char* p : {"b_Create_00", "b_Create_01", "b_Create_02", "b_Create_04"}) click_component(p, cmds, acts);
        CHECK(cmds.size() == 4 && cmds[0] == commands::ev::production(50, 101) && cmds[1] == commands::ev::production(51, 101) &&
              cmds[2] == commands::ev::production(52, 101) && cmds[3] == commands::ev::production(53, 101));
        CHECK(hud.buttons().state(static_cast<uint32_t>(table.find("b_Create_03"))).hidden);
        CHECK(hud.buttons().state(static_cast<uint32_t>(table.find("b_Create_00"))).alt == 0);
        CHECK(hud.buttons().state(static_cast<uint32_t>(table.find("b_planet_tab"))).selected);
        CHECK(hud.buttons().state(static_cast<uint32_t>(table.find("b_dial"))).alt == 1);
        cmds.clear();
        click_component("b_planet_tab", cmds, acts);  // already the land tab: silent
        CHECK(sfx.empty() && cmds.empty());
        click_component("b_space_tab", cmds, acts);
        CHECK(hud.build_space_tab() && sfx.size() == 1 && sfx[0] == "GUI_Dial_Switch_SFX");
        hud.build(f4);
        CHECK(hud.stats().build_buttons == 1 && hud.buttons().state(static_cast<uint32_t>(table.find("b_Create_00"))).alt == 1 &&
              hud.buttons().state(static_cast<uint32_t>(table.find("b_space_tab"))).selected &&
              hud.buttons().state(static_cast<uint32_t>(table.find("b_dial"))).alt == 0);
        click_component("b_Create_00", cmds, acts);
        CHECK(cmds.size() == 1 && cmds[0] == commands::ev::production(55, 101));
        click_component("b_planet_tab", cmds, acts);
        CHECK(!hud.build_space_tab() && sfx.size() == 2);
        f4.land_tab_allowed = false;
        hud.build(f4);
        CHECK(hud.build_space_tab() && sfx.size() == 3 && hud.buttons().state(static_cast<uint32_t>(table.find("b_planet_tab"))).disabled);
        hud.set_build_tab(true);
        CHECK(sfx.size() == 3);
        f4.land_tab_allowed = true;
        hud.build(f4);
        hud.set_build_tab(false);
        CHECK(!hud.build_space_tab() && sfx.size() == 4);
        // #1003 (§5.1.1, HUD +0x21ac saved and restored; map setup re-applies it silently): a loaded game's tab, no sound.
        hud.restore_build_tab(true);
        hud.build(f4);
        CHECK(hud.build_space_tab() && sfx.size() == 4 && hud.buttons().state(static_cast<uint32_t>(table.find("b_space_tab"))).selected);
        hud.restore_build_tab(false);
        hud.build(f4);
        CHECK(!hud.build_space_tab() && sfx.size() == 4 && hud.buttons().state(static_cast<uint32_t>(table.find("b_planet_tab"))).selected);
        hud.set_sfx_hook({});
        {
            const ComponentPlacement& c0 = hud.layout().placement(static_cast<uint32_t>(table.find("b_Create_00")));
            const ComponentPlacement& c1 = hud.layout().placement(static_cast<uint32_t>(table.find("b_Create_01")));
            const ComponentPlacement& c2 = hud.layout().placement(static_cast<uint32_t>(table.find("b_Create_02")));
            CHECK(c0.center.x == c1.center.x && c0.center.y > c1.center.y && std::fabs(c2.center.x - c0.center.x - 54.0f) < 1e-3f &&
                  c2.center.y == c0.center.y);
        }
        hud.build(f);
    }
    // a blocked option (can_enqueue's reason) is greyed, its Tooltip_Text entry follows the reason, a left click
    // is BuildRefused (negative feedback) with no command; the queued count is the Text_Offset2 line.
    GalacticHudFrame f5 = f;
    f5.providers.build_options = [](uint32_t, std::vector<GalacticBuildOption>& out) {
        GalacticBuildOption o;
        o.icon = "i_button_units.tga";
        const HudBuildOption::Block blocks[3] = {HudBuildOption::Block::QueueFull, HudBuildOption::Block::PopCap,
                                                 HudBuildOption::Block::None};
        for (uint16_t k = 0; k < 3; ++k) {
            o.type_index = static_cast<uint16_t>(60 + k);
            o.block = blocks[k];
            o.enabled = o.block == HudBuildOption::Block::None;
            o.queued = k == 2 ? 2u : 0u;
            out.push_back(o);
        }
    };
    hud.build(f5);
    CHECK(hud.stats().build_buttons == 3);
    // #1124 (0x30a6d0 [H]): the price colour follows the planet price against Build_Cost_Credits, dimmed by a full queue or
    // the population cap; the funds never change it.
    CHECK(galactic_price_color(750, 1000, false) == (Rgba8{0, 255, 0, 255}));
    CHECK(galactic_price_color(750, 1000, true) == (Rgba8{0, 128, 0, 255}));
    CHECK(galactic_price_color(1250, 1000, false) == (Rgba8{255, 0, 0, 255}));
    CHECK(galactic_price_color(1250, 1000, true) == (Rgba8{128, 0, 0, 255}));
    CHECK(galactic_price_color(1000, 1000, false) == (Rgba8{255, 255, 255, 200}));
    CHECK(galactic_price_color(1000, 1000, true) == (Rgba8{128, 128, 128, 200}));
    CHECK(galactic_price_color(1000, -1, false) == (Rgba8{255, 255, 255, 200}));
    {
        const char* pads[3] = {"b_Create_00", "b_Create_02", "b_Create_04"};
        const int32_t tips[3] = {0, 1, -1};
        for (int k = 0; k < 3; ++k) {
            const ButtonRuntime& r = hud.buttons().state(static_cast<uint32_t>(table.find(pads[k])));
            CHECK(r.disabled == (k < 2) && r.tooltip_index == tips[k] && r.text2 == (k == 2 ? U"2" : U""));
            // #1097 (0x309af0 [H]): a blocked pad keeps its picture under the grey colour (128, 128, 128); no dark pad.
            CHECK(r.disabled_keeps_icon && r.icon_override == "i_button_units.tga" &&
                  r.tint == (k < 2 ? Rgba8{128, 128, 128, 255} : Rgba8{255, 255, 255, 255}));
        }
        cmds.clear();
        acts.clear();
        for (const char* p : pads) click_component(p, cmds, acts);
        CHECK(cmds.size() == 1 && cmds[0] == commands::ev::production(62, 101));
        CHECK(acts.size() == 2);
        for (size_t k = 0; k < acts.size() && k < 2; ++k)
            CHECK(acts[k].kind() == HudAction::Kind::BuildRefused && acts[k].as<hud_act::BuildRefused>()->type_index == 60u + k &&
                  acts[k].component_name == pads[k] && acts[k].as<hud_act::BuildRefused>()->block == static_cast<int32_t>(k + 1));
    }
}

void test_lua_gui() {
    ComponentTable table;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kGalacticXml), "g.xml");
    table.parse(doc.root());
    HudButtons b;
    b.bind(table);
    TextDatabase text;
    text.add("TEXT_HELLO", u"Hello");
    auto call = [](GuiScriptOp op, std::vector<GuiScriptArg> args) {
        GuiScriptCall c;
        c.op = op;
        c.args = std::move(args);
        return c;
    };
    const uint32_t opt = static_cast<uint32_t>(table.find("b_option_g"));
    std::vector<GuiScriptCall> calls = {
        call(GuiScriptOp::ComponentVisibility, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(false)}),
        call(GuiScriptOp::ComponentEnable, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(false)}),
        call(GuiScriptOp::ComponentText, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(std::string("TEXT_HELLO"))}),
        call(GuiScriptOp::ComponentColor, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(1.0), GuiScriptArg::of(0.5),
                                           GuiScriptArg::of(0.0), GuiScriptArg::of(1.0)}),
        call(GuiScriptOp::TextColor, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(255.0), GuiScriptArg::of(0.0),
                                      GuiScriptArg::of(0.0), GuiScriptArg::of(255.0)}),
        call(GuiScriptOp::ComponentFlash, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(true), GuiScriptArg::of(1.0),
                                           GuiScriptArg::of(1.0)}),
        call(GuiScriptOp::ComponentBlink, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(true), GuiScriptArg::of(1.0),
                                           GuiScriptArg::of(1.0)}),
        call(GuiScriptOp::ButtonIcon, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(std::string("i_icon.tga")),
                                       GuiScriptArg::of(1.0), GuiScriptArg::of(1.0), GuiScriptArg::of(1.0), GuiScriptArg::of(1.0)}),
        call(GuiScriptOp::ComponentPlayAnim, {GuiScriptArg::of(std::string("b_option_g")), GuiScriptArg::of(std::string("Idle")),
                                              GuiScriptArg::of(true), GuiScriptArg::of(1.0)}),
        call(GuiScriptOp::ComponentVisibility, {GuiScriptArg::of(std::string("no_such_component")), GuiScriptArg::of(true)}),
        call(GuiScriptOp::ComponentEnable, {GuiScriptArg::of(std::string("b_option_g"))}),
    };
    std::vector<std::string> errors;
    CHECK(apply_gui_scripts(calls, table, b, &text, 3.0, &errors) == 9 && errors.size() == 2);
    const ButtonRuntime* r = b.find_state(opt);
    CHECK(r && r->hidden && r->disabled && r->text == U"Hello" && (r->tint == Rgba8{255, 128, 0, 255}) && r->text_color_set &&
          (r->text_color == Rgba8{255, 0, 0, 255}) && r->flash && r->blink_start == 3.0 && r->icon_override == "i_icon.tga" &&
          r->anim == "Idle" && r->anim_loop);
    calls = {call(GuiScriptOp::ComponentStopFlash, {GuiScriptArg::of(std::string("b_option_g"))}),
             call(GuiScriptOp::ComponentStopAnim, {GuiScriptArg::of(std::string("b_option_g"))})};
    apply_gui_scripts(calls, table, b, &text, 4.0);
    CHECK(!r->flash && r->anim.empty());
#ifdef ALAMO_UI_HAVE_LUA
    lua::PresentationLog log;
    lua::PresentationEvent& e = log.record(12, lua::PresentationOp::GuiComponentVisibility);
    lua::PresentationArg a0, a1;
    a0.kind = lua::PresentationArg::Kind::String;
    a0.text = "b_option_g";
    a1.kind = lua::PresentationArg::Kind::Bool;
    a1.b = true;
    e.args = {a0, a1};
    log.record(13, lua::PresentationOp::FadeScreenIn);
    std::vector<GuiScriptCall> lc;
    CHECK(gui_script_calls(log, lc) == 1 && lc[0].frame == 12 && lc[0].op == GuiScriptOp::ComponentVisibility &&
          lc[0].args.size() == 2 && lc[0].args[1].b);
    CHECK(apply_gui_scripts(lc, table, b, &text, 5.0) == 1 && !r->hidden);
    // #691 hud_objectives carries Add_Objective's battle-info flag to the HUD.
    lua::StoryModel story;
    story.add_objective("TEXT_BONUS", true);
    story.add_objective("TEXT_OBJ", false);
    const std::vector<HudObjective> ho = hud_objectives(story);
    CHECK(ho.size() == 2 && ho[0].text_key == "TEXT_BONUS" && ho[0].battle_info && ho[1].text_key == "TEXT_OBJ" && !ho[1].battle_info);
#else
    std::printf("lua gui bridge: alamo_lua not configured, skipped\n");
#endif
}

// [port: Gabriel playtest] image pages: when all slots are used the least recently requested one is reused (animated
// cursors alone need more than kGuiImagePages textures); names the host failed to load never take a slot again.
void test_image_pages() {
    GuiImagePages pages;
    std::vector<std::string> names;
    for (uint32_t i = 0; i < kGuiImagePages; ++i) names.push_back("tex_" + std::to_string(i) + ".tga");
    for (const std::string& n : names) CHECK(pages.page(n) >= 0);
    for (GuiImagePages::Entry& e : pages.entries()) pages.set_loaded(e.page, 8, 8);
    const int32_t p0 = pages.page(names[0]);  // touch 0: 1 is now the oldest
    CHECK(pages.resolve(names[0]).valid);
    const int32_t pn = pages.page("cursor_00.tga");
    CHECK(pn >= 0 && pn != p0 && pn == kHudPageImageBase + 1);
    CHECK(!pages.resolve("cursor_00.tga").valid);  // pending upload
    CHECK(pages.entries().size() == kGuiImagePages);
    for (GuiImagePages::Entry& e : pages.entries())
        if (e.width == 0) pages.set_failed(e.page);
    CHECK(pages.page("CURSOR_00.TGA") == -1);       // failed names stay out
    CHECK(pages.page("other.tga") == pn);           // and their slot is reused first
    CHECK(pages.resolve(names[0]).valid && pages.page(names[2]) == kHudPageImageBase + 2);
    // #1489 / #1491: the movie pages (the host writes Bink frames there and clears them to the white page when a movie
    // stops) are never handed out, however many names cycle through the slots.
    GuiImagePages busy;
    bool reserved = false;
    for (uint32_t i = 0; i < 4u * kHudImagePages; ++i) {
        const int32_t p = busy.page("cycle_" + std::to_string(i) + ".tga");
        reserved = reserved || p == kHudPageMovie || p == kHudPageAdvisor || p < kHudPageImageBase || p >= kHudPageCount;
        for (GuiImagePages::Entry& e : busy.entries())
            if (e.width == 0) busy.set_loaded(e.page, 8, 8);
    }
    CHECK(!reserved && busy.entries().size() == kGuiImagePages && kHudPageImageBase + kGuiImagePages == kHudPageAdvisor);
}

#ifdef ALAMO_UI_HAVE_VFS
void test_real_data() {
    const char* root = std::getenv("ALAMO_FOC_DATA");
    if (!root || !*root) {
        std::printf("real gui: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    GuiData gd;
    CHECK(load_gui_data(*files, gd, &err));
    std::printf("real gui: %zu dialogs, %zu controls, %zu ids, %zu skin keys, %zu override sets, %zu fonts, %zu tooltips, %zu warnings%s%s\n",
                gd.script.dialogs().size(), gd.script.control_count(), gd.ids.size(), gd.skin.default_keys(),
                gd.skin.override_sets(), gd.skin.font_entries(), gd.skin.tooltip_count(), gd.script.warnings.size(),
                err.empty() ? "" : "; ", err.c_str());
    for (size_t i = 0; i < gd.script.warnings.size() && i < 5; ++i) std::printf("  %s\n", gd.script.warnings[i].c_str());
    CHECK(gd.script.dialogs().size() == 111 && gd.script.warnings.empty());
    CHECK(gd.script.control_count() > 2400 && gd.ids.size() > 2000);
    CHECK(gd.skin.default_keys() >= 80 && gd.skin.override_sets() >= 80 && gd.skin.font_entries() >= 290);
    // Every symbolic control id resolves in Resource.h.
    size_t unresolved = 0, gadgets[16] = {};
    for (const RcDialog& d : gd.script.dialogs()) {
        if (!gd.ids.id(d.name)) ++unresolved;
        for (const RcControl& c : d.controls) {
            ++gadgets[static_cast<size_t>(c.gadget)];
            // The shipped Resource.h lacks IDC_TEXT_AUDIO_3D_TECHNOLOGY (IDD_AUDIO_OPTIONS_DIALOG): a data defect, ignored.
            if (!c.id.empty() && (c.id[0] < '0' || c.id[0] > '9') && c.id != "IDC_STATIC" && !gd.ids.id(c.id) &&
                c.id != "IDC_TEXT_AUDIO_3D_TECHNOLOGY") {
                ++unresolved;
                std::printf("  unresolved %s in %s\n", c.id.c_str(), d.name.c_str());
            }
        }
    }
    std::printf("real gui: unresolved ids %zu; gadgets:", unresolved);
    for (size_t g = 0; g < 15; ++g)
        if (gadgets[g]) std::printf(" %s %zu", gadget_type_name(static_cast<GuiGadgetType>(g)), gadgets[g]);
    std::printf("\n");
    CHECK(unresolved == 0 && gadgets[static_cast<size_t>(GuiGadgetType::Unknown)] == 0);
    CHECK(gadgets[static_cast<size_t>(GuiGadgetType::CustomImage)] == 718 && gadgets[static_cast<size_t>(GuiGadgetType::RadioButton)] == 122);
    const RcDialog* mm = gd.script.find("IDD_MAIN_MENU_DIALOG");
    CHECK(mm && mm->w == 512 && mm->h == 1024 && mm->find("IDC_MENU_PETRO_LOGO") >= 0 &&
          mm->controls[static_cast<size_t>(mm->find("IDC_MENU_PETRO_LOGO"))].x == -374);
    CHECK(gd.skin.texture("IDD_MAIN_MENU_DIALOG", "", "Frame_Background") == "MenuBack_overlay_panel.tga");
    CHECK(gd.skin.texture("IDD_LAND_BATTLE_LOAD_DIALOG", "", "Frame_Background") == "loadmenuback.tga");
    CHECK(gd.skin.font("IDD_LAND_BATTLE_LOAD_DIALOG", "IDC_STATIC", GuiGadgetType::Text, TextAlign::Left).size == 8.0f);
    // Campaigns from the data layer.
    data::GameDatabase db;
    std::vector<std::string> diag;
    db.load(*files, {}, &diag);
    const CampaignMenu menu = build_campaign_menu(db);
    std::printf("real gui: %zu campaigns -> %zu story, %zu custom, %zu tutorial sets\n", db.campaigns().size(), menu.story.size(),
                menu.custom.size(), menu.tutorials.size());
    for (const CampaignSetInfo& s : menu.custom) std::printf("  custom %s (%zu factions)\n", s.set.c_str(), s.factions.size());
    CHECK(!menu.story.empty() && menu.custom.size() >= 6 && !menu.tutorials.empty());
    // #1032: each listed conquest's planets on the GC setup map picture, inside it. The retail captures count 33 dots on
    // Clusters and 12 on Heart of the Maw.
    bool dots_inside = true, has33 = false, has12 = false;
    for (const CampaignSetInfo& s : menu.custom) {
        std::printf("  map picture %s: %zu dots\n", s.set.c_str(), s.map_dots.size());
        dots_inside = dots_inside && !s.map_dots.empty();
        for (const Vec2f& p : s.map_dots) dots_inside = dots_inside && p.x >= 0.0f && p.x <= 1.0f && p.y >= 0.0f && p.y <= 1.0f;
        has33 = has33 || s.map_dots.size() == 33u;
        has12 = has12 || s.map_dots.size() == 12u;
    }
    CHECK(dots_inside && has33 && has12);
    bool uw = false;
    for (const CampaignSetInfo& s : menu.story)
        for (const CampaignChoice& c : s.factions) uw = uw || c.faction == "Underworld";
    CHECK(uw);
    // The real flow: main menu -> single player -> custom campaign -> start.
    TextDatabase text;
    load_master_text(*files, "ENGLISH", text);
    TextureAtlas atlas;
    auto raster = make_box_rasterizer();
    FontCache fonts(*raster);
    GuiManager gui;
    gui.init(gd.script, gd.skin, atlas, fonts, &text);
    gui.resize(1024, 768);
    FrontEnd fe;
    MenuProviders providers;
    providers.skirmish_factions = {{"Rebel", "TEXT_FACTION_REBELS"}, {"Empire", "TEXT_FACTION_EMPIRE"}, {"Underworld", "TEXT_FACTION_UNDERWORLD"}};
    fe.init(gui, menu, providers);
    fe.show_main_menu();
    std::vector<MenuAction> acts;
    auto clicked = [&](std::string_view dialog, std::string_view control) {
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::Clicked;
        e[0].dialog = std::string(dialog);
        e[0].control = std::string(control);
        fe.update(e, InputFrame{}, acts);
    };
    clicked("IDD_MAIN_MENU_DIALOG", "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES");
    clicked("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG", "IDC_CUSTOM_CAMPAIGN_BUTTON");
    CHECK(fe.top() == "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG");
    GuiDialog* st = gui.top();
    CHECK(st && st->get("IDC_STAGING_MAP_LIST")->items.size() == menu.custom.size() && st->get("IDC_FACTION_COMBO")->items.size() == 3);
    CHECK(st && st->set_selected("IDC_FACTION_COMBO", fe.staging_faction_row()));
    clicked("IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG", "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::StartCampaign && db.find_campaign(acts[0].campaign) != nullptr);
    if (!acts.empty()) std::printf("real gui: start %s as %s\n", acts[0].campaign.c_str(), acts[0].faction.c_str());
    for (const char* k : {"TEXT_BUTTON_YES", "TEXT_BUTTON_NO", "TEXT_BUTTON_QUIT_GAME", "TEXT_TEST_OBJECTIVE_HEADER", "TEXT_DIFFICULTY_EASY_NAME",
                          "TEXT_FACTION_EMPIRE", "TEXT_FACTION_REBEL", "TEXT_FACTION_UNDERWORLD", "TEXT_BUTTON_BEGIN"})
        std::printf("real gui: text key %s %s\n", k, text.find(k) ? "found" : "MISSING");
}
#else
void test_real_data() { std::printf("real gui: alamo_vfs not configured, skipped\n"); }
#endif

void test_campaign_menu_faction_text_id() {
    // #1535: mods that reuse internal faction names (e.g. Rebel / Empire) with custom Factions.xml <Text_ID>
    // must display those Text_IDs in Galactic Conquest (IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG) and story campaign menus.
    Env env;
    static constexpr const char* kStagingRc = R"(
IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG DIALOGEX 0, 0, 800, 600
BEGIN
    LISTBOX         IDC_STAGING_MAP_LIST, 20, 40, 240, 300
    COMBOBOX        IDC_FACTION_COMBO, 20, 10, 200, 80
    LTEXT           "", IDC_CAMPAIGN_DESCRIPTION, 280, 40, 300, 300
    PUSHBUTTON      "Play", IDC_PLAY_BUTTON, 20, 360, 100, 24
    PUSHBUTTON      "Cancel", IDC_CANCEL_BUTTON, 130, 360, 100, 24
END
)";
    std::string rc_err;
    CHECK(env.script.parse(std::string(kRc) + kStagingRc, &rc_err));
    env.gui.init(env.script, env.skin, env.atlas, env.fonts, &env.text);
    env.gui.resize(1024, 768);
    env.text.add("TEXT_FACTION_REBEL", u"Rebel Alliance");
    env.text.add("TEXT_FACTION_EMPIRE", u"Galactic Empire");
    env.text.add("TEXT_FACTION_CIS", u"Confederacy of Independent Systems");
    env.text.add("TEXT_FACTION_REPUBLIC", u"Galactic Republic");
    env.text.add("TEXT_FACTION_SECTORFORCES", u"Sector Forces");
    env.text.add("TEXT_FACTION_FALLBACK_SIDE", u"Fallback Side");
    CHECK(faction_label_key(env.text, "Empire", "TEXT_FACTION_REPUBLIC") == "TEXT_FACTION_REPUBLIC");
    CHECK(faction_label_key(env.text, "Fallback_Side", "MISSING") == "TEXT_FACTION_FALLBACK_SIDE");
    CHECK(faction_label_key(env.text, "UnknownSide", "MISSING").empty());
    const Rgba8 fallback{6, 7, 8, 255};
    const auto named = chart_faction(env.text, "Empire", "TEXT_FACTION_REPUBLIC", "12,34,56,bad", fallback);
    CHECK((named.first == U"Galactic Republic" && named.second == Rgba8{12, 34, 56, 255}));
    const auto guessed = chart_faction(env.text, "Fallback_Side", "MISSING", "12,34,bad", fallback);
    CHECK(guessed.first == U"Fallback Side" && guessed.second == fallback);
    const auto raw = chart_faction(env.text, "UnknownSide", "", "1e50,34,56", fallback);
    CHECK((raw.first == U"UnknownSide" && raw.second == Rgba8{255, 34, 56, 255}));
    CHECK(chart_faction(env.text, "UnknownSide", "", "", fallback).second == fallback);
    CampaignMenu menu;
    {
        CampaignSetInfo s;
        s.set = "CloneWars_Small";
        s.text_id = "TEXT_CW_SMALL";
        s.custom = true;
        s.factions = {{"CW_Rep", "Empire"}, {"CW_CIS", "Rebel"}, {"CW_Sec", "Sector_Forces"}, {"CW_Fb", "Fallback_Side"}};
        menu.custom.push_back(s);
        menu.story.push_back(s);
    }
    MenuProviders p;
    p.skirmish_factions = {{"Empire", ""}, {"Rebel", ""}, {"Sector_Forces", ""}, {"Fallback_Side", ""}};
    p.faction_text_id = [](std::string_view name) -> std::string {
        if (name == "Empire") return "TEXT_FACTION_REPUBLIC";
        if (name == "Rebel") return "TEXT_FACTION_CIS";
        if (name == "Sector_Forces") return "TEXT_FACTION_SECTORFORCES";
        return {};
    };
    FrontEnd fe;
    fe.init(env.gui, menu, p);
    fe.show_main_menu();
    std::vector<MenuAction> acts;
    auto clicked = [&](std::string_view dlg, std::string_view ctl) {
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::Clicked;
        e[0].dialog = std::string(dlg);
        e[0].control = std::string(ctl);
        fe.update(e, InputFrame{}, acts);
    };
    clicked("IDD_MAIN_MENU_DIALOG", "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES");
    clicked("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG", "IDC_CUSTOM_CAMPAIGN_BUTTON");
    CHECK(fe.top() == "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG");
    const GuiDialog* st = env.gui.top();
    const GuiControl* fc = st ? st->get("IDC_FACTION_COMBO") : nullptr;
    CHECK(fc && fc->items.size() == 4);
    if (fc && fc->items.size() == 4) {
        CHECK(fc->items[0] == U"Galactic Republic");
        CHECK(fc->items[1] == U"Confederacy of Independent Systems");
        CHECK(fc->items[2] == U"Sector Forces");
        CHECK(fc->items[3] == U"Fallback Side");
    }
    clicked("IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG", "IDC_CANCEL_BUTTON");
    clicked("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG", "IDC_NEW_CAMPAIGN_BUTTON");
    CHECK(fe.top() == "IDD_CAMPAIGN_SELECTION_DIALOG");
    const GuiDialog* cs = env.gui.top();
    CHECK(cs && cs->get("IDC_PLAY_FACTION_A_BUTTON")->text == U"Galactic Republic");
    CHECK(cs && cs->get("IDC_PLAY_FACTION_B_BUTTON")->text == U"Confederacy of Independent Systems");
}

void test_save_eligibility_async() {
    // #1928 (Simulation 14a): async save eligibility state machine on IDD_SAVE_GAME_DIALOG.
    Env env;
    CampaignMenu menu;
    std::vector<SaveGameInfo> saves = {{"save_a", U"Save A"}, {"save_b", U"Save B"}};
    std::vector<uint64_t> started;
    std::vector<uint64_t> closed;
    SaveEligibilityStatus initial{SaveEligibility::Pending, U"Checking save eligibility..."};
    MenuProviders p;
    p.saves = [&] { return saves; };
    p.save_eligibility_start = [&](uint64_t id) {
        started.push_back(id);
        return initial;
    };
    p.save_dialog_closed = [&](uint64_t id) { closed.push_back(id); };

    FrontEnd fe;
    fe.init(env.gui, menu, p);
    fe.show_pause_menu();
    std::vector<MenuAction> acts;
    auto step = [&](std::vector<GuiEvent> ev) { fe.update(ev, env.last, acts); };
    auto select_row = [&](GuiDialog& sv, int32_t row) {
        sv.set_selected("IDC_SAVE_GAME_LIST", row);
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::SelectionChanged;
        e[0].dialog = "IDD_SAVE_GAME_DIALOG";
        e[0].control = "IDC_SAVE_GAME_LIST";
        e[0].value = row;
        step(e);
    };
    auto submit_edit = [&] {
        std::vector<GuiEvent> e(1);
        e[0].kind = GuiEvent::Kind::Submitted;
        e[0].dialog = "IDD_SAVE_GAME_DIALOG";
        e[0].control = "IDC_SAVE_GAME_NAME_EDIT";
        step(e);
    };

    // 1. Opening with Pending disables Save & edit, ignores submit/SelectionChanged, keeps Delete & Esc active.
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    GuiDialog* sv = env.gui.top();
    CHECK(fe.top() == "IDD_SAVE_GAME_DIALOG" && fe.save_dialog_instance() == 1);
    CHECK((started == std::vector<uint64_t>{1}) && closed.empty());
    CHECK(!sv->get("IDC_SAVE_GAME_BUTTON")->enabled && !sv->get("IDC_SAVE_GAME_NAME_EDIT")->enabled &&
          sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"Checking save eligibility...");
    CHECK(sv->get("IDC_SAVE_CANCEL_BUTTON")->enabled && sv->get("IDC_DELETE_GAME_BUTTON")->enabled);

    select_row(*sv, 1);
    CHECK(sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"Checking save eligibility...");
    acts.clear();
    submit_edit();
    step(env.click(*sv, "IDC_SAVE_GAME_BUTTON"));
    CHECK(acts.empty() && fe.top() == "IDD_SAVE_GAME_DIALOG");

    // Delete stays responsive while Pending; pushing/popping confirmation does not close the Save dialog.
    step(env.click(*sv, "IDC_DELETE_GAME_BUTTON"));
    CHECK(fe.top() == "IDD_DIALOG_BOX_QUIT_CONFIRM" &&
          env.gui.top()->get("IDC_USER_TEXT_STRING_1")->text == U"save_b" && closed.empty());
    step(env.click(*env.gui.top(), "IDC_DIALOG_BOX_BUTTON_RIGHT"));
    CHECK(fe.top() == "IDD_SAVE_GAME_DIALOG" && closed.empty() && fe.save_dialog_instance() == 1);

    // Esc closes while Pending and notifies save_dialog_closed with instance 1.
    step(env.frame({0, 0}, false, {vk::kEscape}));
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG" && (closed == std::vector<uint64_t>{1}));

    // 2. Delivering Allowed for the matching dialog_instance enables Save & edit and fills selected row's name.
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    sv = env.gui.top();
    CHECK(fe.top() == "IDD_SAVE_GAME_DIALOG" && fe.save_dialog_instance() == 2);
    CHECK((started == std::vector<uint64_t>{1, 2}));
    select_row(*sv, 1);
    CHECK(sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"Checking save eligibility...");
    fe.set_save_eligibility({SaveEligibility::Allowed, {}, 2});
    CHECK(sv->get("IDC_SAVE_GAME_BUTTON")->enabled && sv->get("IDC_SAVE_GAME_NAME_EDIT")->enabled &&
          sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"save_b");
    acts.clear();
    step(env.click(*sv, "IDC_SAVE_GAME_BUTTON"));
    CHECK(acts.size() == 1 && acts[0].kind == MenuAction::Kind::SaveGame && acts[0].save == "save_b");
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG" && (closed == std::vector<uint64_t>{1, 2}));

    // 3. Same-tick close & reopen increments dialog_instance, calls save_dialog_closed(old_id), and ignores stale Allowed.
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    const uint64_t old_id = fe.save_dialog_instance();
    CHECK(old_id == 3 && fe.top() == "IDD_SAVE_GAME_DIALOG");
    step(env.click(*env.gui.top(), "IDC_SAVE_CANCEL_BUTTON"));
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG" && (closed == std::vector<uint64_t>{1, 2, 3}));
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    sv = env.gui.top();
    const uint64_t new_id = fe.save_dialog_instance();
    CHECK(new_id == old_id + 1 && fe.top() == "IDD_SAVE_GAME_DIALOG");
    CHECK(!sv->get("IDC_SAVE_GAME_BUTTON")->enabled && !sv->get("IDC_SAVE_GAME_NAME_EDIT")->enabled);
    // Late Allowed reply tagged with old_id must be ignored.
    fe.set_save_eligibility({SaveEligibility::Allowed, {}, old_id});
    CHECK(!sv->get("IDC_SAVE_GAME_BUTTON")->enabled && !sv->get("IDC_SAVE_GAME_NAME_EDIT")->enabled &&
          sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"Checking save eligibility...");

    // 4. Delivering Blocked with refusal reason keeps Save disabled and displays the refusal text.
    fe.set_save_eligibility({SaveEligibility::Blocked, U"Cannot save during space battle", new_id});
    CHECK(!sv->get("IDC_SAVE_GAME_BUTTON")->enabled && !sv->get("IDC_SAVE_GAME_NAME_EDIT")->enabled &&
          sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"Cannot save during space battle");
    select_row(*sv, 0);
    CHECK(sv->get("IDC_SAVE_GAME_NAME_EDIT")->text == U"Cannot save during space battle");
    acts.clear();
    submit_edit();
    step(env.click(*sv, "IDC_SAVE_GAME_BUTTON"));
    CHECK(acts.empty() && fe.top() == "IDD_SAVE_GAME_DIALOG");
    step(env.click(*sv, "IDC_SAVE_CANCEL_BUTTON"));
    CHECK(fe.top() == "IDD_GAME_OPTIONS_DIALOG" && (closed == std::vector<uint64_t>{1, 2, 3, 4}));

    // Reply while Save dialog is closed is ignored; wildcard dialog_instance == 0 applies to open dialog;
    // close_pause_menu() closes Save and notifies save_dialog_closed.
    fe.set_save_eligibility({SaveEligibility::Allowed, {}, 0});
    step(env.click(*env.gui.top(), "IDC_SAVE_GAME"));
    sv = env.gui.top();
    CHECK(fe.save_dialog_instance() == 5 && !sv->get("IDC_SAVE_GAME_BUTTON")->enabled);
    fe.set_save_eligibility({SaveEligibility::Allowed, {}, 0});
    CHECK(sv->get("IDC_SAVE_GAME_BUTTON")->enabled && sv->get("IDC_SAVE_GAME_NAME_EDIT")->enabled &&
          sv->get("IDC_SAVE_GAME_NAME_EDIT")->text.empty());
    fe.close_pause_menu();
    CHECK((closed == std::vector<uint64_t>{1, 2, 3, 4, 5}));
}

}  // namespace

ALAMO_TEST_MAIN("alamo_ui_gui_tests") {
    if (alamo::test::run_synthetic_part()) {
        test_parse();
        test_placement();
        test_routing_and_controls();
        test_static_whole_words();
        test_static_empty_lines();
        test_widgets_ui5();
        test_campaign_menu_is_listed();
        test_campaign_menu_fields();
        test_campaign_menu_tutorial_flag();
        test_campaign_menu_faction_text_id();
        test_menus();
        test_save_eligibility_async();
        test_main_campaign();
        test_load_screen();
        test_galactic_hud();
        test_galactic_dialogs();
        test_base_layout_caption();
        test_organiser_structure_row();
        test_lua_gui();
        test_image_pages();
    }
    if (alamo::test::run_retail_part()) {
        test_real_data();
    }
    if (g_fail) {
        std::printf("alamo_ui_gui_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_ui_gui_tests: all passed\n");
    return 0;
}
