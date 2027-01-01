#include "menu_dialogs.hpp"
#include "alamo/ui/option_fields.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <span>

#include "alamo/core/ascii.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/data/xml_color.hpp"
#include "alamo/ui/hud_components.hpp"  // utf8_to_utf32
#include "ui_strings.hpp"

namespace alamo::ui {
using namespace menu_detail;

namespace {

std::string trimmed(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

// [port: Gabriel] Display / Graphics split (2026-11-13): the options menus get a Graphics button under Video (renamed
// Display); the buttons below it move down one row. In-game options: the
// seven buttons are re-spaced 36 apart in the shipped dialog's height (Audio at 60, Back at 275 stay).
struct ButtonMove {
    const char* id;
    float up;  // canvas units, + = up
};
// EaW's main options dialog (Thrawn's Revenge ships it) has IDC_MAIN_OPTIONS_NETWORK where FoC has IDC_MAIN_OPTIONS_MODS
// (265, 598): it moves too, or the Graphics button lands on it.
// Seven rows 34 units apart, not 36: the last button, 32 high with its skin, stays on the screen.
constexpr ButtonMove kMainOptionsMoves[] = {{"IDC_MAIN_OPTIONS_VIDEO", 2.0f},      {"IDC_PORT_MAIN_OPTIONS_GRAPHICS", 4.0f},
                                            {"IDC_MAIN_OPTIONS_MODS", -30.0f},     {"IDC_MAIN_OPTIONS_NETWORK", -30.0f},
                                            {"IDC_MAIN_OPTIONS_KEYBOARD", -28.0f}, {"IDC_MAIN_OPTIONS_GAMEPLAY", -26.0f},
                                            {"IDC_OK_MAIN", -24.0f}};
constexpr ButtonMove kInGameOptionsMoves[] = {{"IDC_IN_GAME_OPTIONS_VIDEO", 7.0f},
                                              {"IDC_IN_GAME_OPTIONS_NETWORK", -22.0f},
                                              {"IDC_IN_GAME_OPTIONS_KEYBOARD", -15.0f},
                                              {"IDC_IN_GAME_OPTIONS_GAMEPLAY", -8.0f}};

}  // namespace

const char* menu_action_name(MenuAction::Kind k) {
    switch (k) {
        case MenuAction::Kind::StartCampaign: return "StartCampaign";
        case MenuAction::Kind::StartSkirmish: return "StartSkirmish";
        case MenuAction::Kind::StartTutorial: return "StartTutorial";
        case MenuAction::Kind::LoadGame: return "LoadGame";
        case MenuAction::Kind::SaveGame: return "SaveGame";
        case MenuAction::Kind::DeleteSave: return "DeleteSave";
        case MenuAction::Kind::ResumeGame: return "ResumeGame";
        case MenuAction::Kind::QuitToMainMenu: return "QuitToMainMenu";
        case MenuAction::Kind::ExitGame: return "ExitGame";
        case MenuAction::Kind::ShowCredits: return "ShowCredits";
        case MenuAction::Kind::PreviewAudio: return "PreviewAudio";
        case MenuAction::Kind::ApplyAudio: return "ApplyAudio";
        case MenuAction::Kind::ApplyVideo: return "ApplyVideo";
        case MenuAction::Kind::ApplyGameplay: return "ApplyGameplay";
        case MenuAction::Kind::KeybindingsChanged: return "KeybindingsChanged";
        case MenuAction::Kind::ApplyAdvancedVideo: return "ApplyAdvancedVideo";
        case MenuAction::Kind::ApplyCamera: return "ApplyCamera";
        case MenuAction::Kind::CheckMod: return "CheckMod";
        case MenuAction::Kind::LaunchMod: return "LaunchMod";
        case MenuAction::Kind::TestAudioSfx: return "TestAudioSfx";
        case MenuAction::Kind::TestAudioSpeech: return "TestAudioSpeech";
        case MenuAction::Kind::StopAudioTest: return "StopAudioTest";
        case MenuAction::Kind::TutorialSuggested: return "TutorialSuggested";
        case MenuAction::Kind::RunBenchmark: return "RunBenchmark";
    }
    return "?";
}

// [port-text-begin: the port's dialogs in GUIDialogs.rc syntax; a caption that is no TEXT_* key goes through
// GuiManager::caption_text, which shows it as a port string]
// [port: Gabriel] the port's camera / controls dialog, in the GUIDialogs.rc syntax (skinned by the Default skin).
const char* const kPortDialogsRc = R"RC(
IDD_PORT_CAMERA_CONTROLS_DIALOG DIALOGEX 0, 0, 560, 588
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "MS Sans Serif", 0, 0, 0x0
BEGIN
    LTEXT           "Camera Controls",IDC_STATIC_MEDIUM,17,10,483,17
    RTEXT           "Tactical Camera Mode",IDC_STATIC,16,34,200,18
    COMBOBOX        IDC_PORT_CAMERA_MODE,226,34,200,80,CBS_DROPDOWNLIST | WS_TABSTOP
    CONTROL         "LMB + RMB Chord Orbit (Tactical 360)",IDC_PORT_CHORD_ORBIT,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,226,56,310,20
    RTEXT           "Galactic Field of View",IDC_PORT_GALACTIC_FOV_TEXT,16,80,200,18
    CONTROL         "",IDC_PORT_GALACTIC_FOV_SLIDER,"msctls_trackbar32",TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,226,80,240,18
    LTEXT           "27",IDC_PORT_GALACTIC_FOV_VALUE,476,80,60,18
    RTEXT           "Tactical Field of View",IDC_PORT_TACTICAL_FOV_TEXT,16,104,200,18
    CONTROL         "",IDC_PORT_TACTICAL_FOV_SLIDER,"msctls_trackbar32",TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,226,104,240,18
    LTEXT           "55",IDC_PORT_TACTICAL_FOV_VALUE,476,104,60,18
    RTEXT           "Pause",IDC_STATIC,16,132,200,18
    EDITTEXT        IDC_EDIT_PORT_PAUSE,226,132,150,18,ES_AUTOHSCROLL
    RTEXT           "Scroll Up / Down",IDC_STATIC,16,154,200,18
    EDITTEXT        IDC_EDIT_PORT_SCROLL_UP,226,154,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_SCROLL_DOWN,386,154,150,18,ES_AUTOHSCROLL
    RTEXT           "Scroll Left / Right",IDC_STATIC,16,176,200,18
    EDITTEXT        IDC_EDIT_PORT_SCROLL_LEFT,226,176,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_SCROLL_RIGHT,386,176,150,18,ES_AUTOHSCROLL
    RTEXT           "Rotate Left / Right",IDC_STATIC,16,198,200,18
    EDITTEXT        IDC_EDIT_PORT_YAW_LEFT,226,198,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_YAW_RIGHT,386,198,150,18,ES_AUTOHSCROLL
    RTEXT           "Pitch Up / Down",IDC_STATIC,16,220,200,18
    EDITTEXT        IDC_EDIT_PORT_PITCH_UP,226,220,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_PITCH_DOWN,386,220,150,18,ES_AUTOHSCROLL
    RTEXT           "Roll Left / Right",IDC_STATIC,16,242,200,18
    EDITTEXT        IDC_EDIT_PORT_ROLL_LEFT,226,242,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_ROLL_RIGHT,386,242,150,18,ES_AUTOHSCROLL
    RTEXT           "Zoom In / Out",IDC_STATIC,16,264,200,18
    EDITTEXT        IDC_EDIT_PORT_ZOOM_IN,226,264,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_ZOOM_OUT,386,264,150,18,ES_AUTOHSCROLL
    RTEXT           "Galactic Map Zoom In / Out",IDC_STATIC,16,286,200,18
    EDITTEXT        IDC_EDIT_PORT_GALACTIC_ZOOM_IN,226,286,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_GALACTIC_ZOOM_OUT,386,286,150,18,ES_AUTOHSCROLL
    RTEXT           "Level Horizon / Focus",IDC_STATIC,16,308,200,18
    EDITTEXT        IDC_EDIT_PORT_LEVEL_HORIZON,226,308,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_FOCUS_SELECTION,386,308,150,18,ES_AUTOHSCROLL
    RTEXT           "Fighter / Bomber Wing",IDC_STATIC,16,330,200,18
    EDITTEXT        IDC_EDIT_PORT_FIGHTER_WING,226,330,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_BOMBER_WING,386,330,150,18,ES_AUTOHSCROLL
    RTEXT           "Fleet Create / Ungroup",IDC_STATIC,16,352,200,18
    EDITTEXT        IDC_EDIT_PORT_FLEET_CREATE,226,352,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_FLEET_UNGROUP,386,352,150,18,ES_AUTOHSCROLL
    RTEXT           "Fleet Lock / Cohesion",IDC_STATIC,16,374,200,18
    EDITTEXT        IDC_EDIT_PORT_FLEET_LOCK,226,374,150,18,ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_PORT_FLEET_COHESION,386,374,150,18,ES_AUTOHSCROLL
    RTEXT           "Queue Orders With",IDC_STATIC,16,406,200,18
    COMBOBOX        IDC_PORT_QUEUE_MODIFIER,226,406,150,80,CBS_DROPDOWNLIST | WS_TABSTOP
    CONTROL         "Show Unit Path Lines",IDC_PORT_SHOW_PATH_LINES,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,226,434,310,23
    CONTROL         "Fleet Groups (new games)",IDC_PORT_FLEET_GROUPS,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,226,460,310,23
    PUSHBUTTON     "TEXT_BUTTON_CANCEL",IDC_CANCEL_BUTTON,14,546,160,24
    PUSHBUTTON      "TEXT_BUTTON_DEFAULTS",IDC_DEFAULTS_BUTTON,200,546,160,24
    PUSHBUTTON      "TEXT_BUTTON_ACCEPT",IDC_BUTTON_ACCEPT,386,546,160,24
END
IDD_PORT_MODS_DIALOG DIALOGEX 0, 0, 760, 440
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "MS Sans Serif", 0, 0, 0x0
BEGIN
    LTEXT           "Mods",IDC_STATIC_MEDIUM,17,10,483,17
    LTEXT           "Installed",IDC_PORT_MODS_LIST_TEXT,16,40,320,16
    LISTBOX         IDC_PORT_MODS_LIST,16,58,320,326,LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    LTEXT           "Load report",IDC_PORT_MODS_REPORT_TEXT,350,40,394,16
    LISTBOX         IDC_PORT_MODS_REPORT,350,58,394,326,LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    PUSHBUTTON      "TEXT_BUTTON_BACK",IDC_CANCEL_BUTTON,14,398,160,24
    PUSHBUTTON      "Launch",IDC_PORT_MODS_LAUNCH,586,398,160,24
END
IDD_PORT_BENCH_DIALOG DIALOGEX 0, 0, 760, 440
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "MS Sans Serif", 0, 0, 0x0
BEGIN
    LTEXT           "Benchmark",IDC_STATIC_MEDIUM,17,10,483,17
    LTEXT           "Scenes",IDC_PORT_BENCH_LIST_TEXT,16,40,320,16
    LISTBOX         IDC_PORT_BENCH_LIST,16,58,320,326,LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    LTEXT           "Results",IDC_PORT_BENCH_RESULTS_TEXT,350,40,394,16
    LISTBOX         IDC_PORT_BENCH_RESULTS,350,58,394,326,LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    PUSHBUTTON      "TEXT_BUTTON_BACK",IDC_CANCEL_BUTTON,14,398,160,24
    PUSHBUTTON      "Run",IDC_PORT_BENCH_RUN,586,398,160,24
END
)RC";

const char* const kPortDialogExtensionsRc = R"RC(
IDD_MAIN_OPTIONS_DIALOG DIALOGEX 0, 0, 512, 1024
BEGIN
    PUSHBUTTON      "Graphics",IDC_PORT_MAIN_OPTIONS_GRAPHICS,265,598,236,21
END
IDD_IN_GAME_OPTIONS_DIALOG DIALOGEX 0, 0, 321, 328
BEGIN
    PUSHBUTTON      "Graphics",IDC_PORT_IN_GAME_OPTIONS_GRAPHICS,41,132,239,21
END
IDD_VIDEO_OPTIONS_DIALOG DIALOGEX 0, 0, 570, 454
BEGIN
    LTEXT           "V-Sync Mode",IDC_PORT_VSYNC_MODE_TEXT,357,69,188,18
    COMBOBOX        IDC_PORT_VSYNC_MODE,357,89,188,120,CBS_DROPDOWNLIST | WS_TABSTOP
    LTEXT           "Frame Rate Cap",IDC_PORT_FRAME_CAP_TEXT,357,115,188,18
    COMBOBOX        IDC_PORT_FRAME_CAP,357,135,188,120,CBS_DROPDOWNLIST | WS_TABSTOP
    CONTROL         "",IDC_PORT_FRAME_CAP_SLIDER,"msctls_trackbar32",TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,357,163,138,18
    LTEXT           "",IDC_PORT_FRAME_CAP_VALUE,499,163,46,18
    RTEXT           "",IDC_PORT_GAMMA_VALUE,143,297,32,21
    LTEXT           "",IDC_PORT_DISPLAY_INFO,22,399,526,18
    LTEXT           "Display Mode",IDC_PORT_WINDOW_MODE_TEXT,264,350,89,18
    COMBOBOX        IDC_PORT_WINDOW_MODE,357,348,191,120,CBS_DROPDOWNLIST | WS_TABSTOP
    LTEXT           "UI Scale",IDC_PORT_UI_SCALE_TEXT,264,376,112,18
    COMBOBOX        IDC_PORT_UI_SCALE,378,374,170,130,CBS_DROPDOWNLIST | WS_TABSTOP
END
IDD_ADVANCED_VIDEO_OPTIONS_DIALOG DIALOGEX 0, 0, 571, 454
BEGIN
    LTEXT           "TEXT_DETAIL_LEVEL",IDC_PORT_DETAIL_LEVEL_TEXT,9,43,173,8
    COMBOBOX        IDC_PORT_DETAIL_LEVEL,230,40,251,130,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PORT_PARTICLE_DETAIL,230,68,251,108,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PORT_MESH_DETAIL,230,96,251,108,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PORT_WATER_DETAIL,230,124,251,88,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PORT_SHADER_DETAIL,230,152,251,108,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PORT_TEXTURE_DETAIL,230,180,251,88,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PORT_SHADOW_DETAIL,230,208,251,108,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PORT_ENVIRONMENT_DETAIL,230,236,251,108,CBS_DROPDOWNLIST | WS_TABSTOP
    LTEXT           "TEXT_ANTI_ALIASING",IDC_PORT_ANTI_ALIASING_TEXT,9,267,173,8
    COMBOBOX        IDC_PORT_ANTI_ALIASING,230,264,251,145,CBS_DROPDOWNLIST | WS_TABSTOP
    LTEXT           "Upscaler",IDC_PORT_UPSCALER_TEXT,252,300,122,18
    COMBOBOX        IDC_PORT_UPSCALER,252,318,122,88,CBS_DROPDOWNLIST | WS_TABSTOP
    LTEXT           "Upscaler Quality",IDC_PORT_UPSCALE_QUALITY_TEXT,386,300,170,18
    COMBOBOX        IDC_PORT_UPSCALE_QUALITY,386,318,170,130,CBS_DROPDOWNLIST | WS_TABSTOP
    LTEXT           "Anisotropy",IDC_PORT_ANISOTROPY_TEXT,252,348,122,18
    COMBOBOX        IDC_PORT_ANISOTROPY,252,366,122,120,CBS_DROPDOWNLIST | WS_TABSTOP
    LTEXT           "Render Scale",IDC_PORT_RENDER_SCALE_TEXT,386,348,170,18
    COMBOBOX        IDC_PORT_RENDER_SCALE,386,366,170,140,CBS_DROPDOWNLIST | WS_TABSTOP
    CONTROL         "Ambient Occlusion",IDC_PORT_AMBIENT_OCCLUSION,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,33,385,215,23
END
)RC";
// [port-text-end]

std::u32string hotkey_action_label(uint16_t slot) {
    if (slot >= kHotkeySlots) return {};
    std::string_view n = hotkey_slots()[slot].name;
    if (n.starts_with("Ability_")) n.remove_prefix(8);
    if (n.starts_with("FoC")) n.remove_prefix(3);
    std::u32string out;
    for (size_t i = 0; i < n.size(); ++i) {
        const char c = n[i];
        const char p = i > 0 ? n[i - 1] : ' ';
        const bool upper = c >= 'A' && c <= 'Z', digit = c >= '0' && c <= '9';
        const bool p_lower = p >= 'a' && p <= 'z', p_digit = p >= '0' && p <= '9';
        if (i > 0 && ((upper && (p_lower || p_digit)) || (digit && !p_digit))) out.push_back(U' ');
        out.push_back(static_cast<char32_t>(static_cast<unsigned char>(c)));
    }
    return out;
}

// UI5 t09 (legacy docs/re/UI.md §4.3 "Capture"): the keyboard dialog's label text of each original slot 0..122, in slot order (the
// retail table next to the IDC_EDIT_* names); a derived group slot 123..152 is reported as its group slot.
const char* hotkey_action_text_id(uint16_t slot) {
    static constexpr const char* kIds[123] = {
        "TEXT_GROUP_1_SELECT", "TEXT_GROUP_2_SELECT", "TEXT_GROUP_3_SELECT", "TEXT_GROUP_4_SELECT",
        "TEXT_GROUP_5_SELECT", "TEXT_GROUP_6_SELECT", "TEXT_GROUP_7_SELECT", "TEXT_GROUP_8_SELECT",
        "TEXT_GROUP_9_SELECT", "TEXT_GROUP_0_SELECT", "TEXT_SELECT_ALL", "TEXT_SELECT_LIKE", "TEXT_NEXT_UNIT",
        "TEXT_PREV_UNIT", "TEXT_GUARD", "TEXT_ATTACK", "TEXT_STOP", "TEXT_MOVE", "TEXT_WAYPOINT", "TEXT_RETREAT",
        "TEXT_REINFORCE", "TEXT_PLACE_BEACON", "TEXT_SUPER_WEAPON", "TEXT_ATTACK_MOVE",
        "TEXT_TOOLTIP_ABILITY_DEPLOY_NAME", "TEXT_TOOLTIP_ABILITY_SPREAD_OUT_NAME", "TEXT_TOOLTIP_ABILITY_JET_PACK_NAME",
        "TEXT_TOOLTIP_ABILITY_STICKY_BOMB_NAME", "TEXT_TOOLTIP_ABILITY_UNTARGETED_STICKY_BOMB_NAME",
        "TEXT_TOOLTIP_ABILITY_ROCKET_ATTACK_NAME", "TEXT_TOOLTIP_ABILITY_CABLE_ATTACK_NAME",
        "TEXT_TOOLTIP_ABILITY_FOW_REVEAL_PING_NAME", "TEXT_TOOLTIP_ABILITY_POWER_TO_WEAPONS_NAME",
        "TEXT_TOOLTIP_ABILITY_SELF_DESTRUCT_NAME", "TEXT_TOOLTIP_ABILITY_DEPLOY_TROOPERS_NAME",
        "TEXT_TOOLTIP_ABILITY_MAXIMUM_FIREPOWER_NAME", "TEXT_TOOLTIP_ABILITY_SPRINT_NAME", "TEXT_TOOLTIP_SYSTEM_CONTROL",
        "TEXT_TOOLTIP_ABILITY_PLACE_REMOTE_BOMB_NAME", "TEXT_TOOLTIP_ABILITY_DETONATE_REMOTE_BOMB_NAME",
        "TEXT_TOOLTIP_ABILITY_FIRE_LOBBING_SUPERWEAPON_NAME", "TEXT_TOOLTIP_ABILITY_LASER_DEFENSE_NAME",
        "TEXT_TOOLTIP_ABILITY_STIM_PACK_NAME", "TEXT_TOOLTIP_ABILITY_SWAP_WEAPONS_NAME",
        "TEXT_TOOLTIP_ABILITY_MINOR_DRAIN_LIFE_NAME", "TEXT_TOOLTIP_ABILITY_PROXIMITY_MINES_NAME",
        "TEXT_TOOLTIP_ABILITY_DEFEND_NAME", "TEXT_TOOLTIP_ABILITY_TRACTOR_BEAM_NAME",
        "TEXT_TOOLTIP_ABILITY_INTERDICT_NAME", "TEXT_TOOLTIP_ABILITY_BARRAGE_NAME", "TEXT_TOOLTIP_ABILITY_HUNT_NAME",
        "TEXT_TOOLTIP_ABILITY_TURBO_NAME", "TEXT_TOOLTIP_ABILITY_LURE_NAME", "TEXT_TOOLTIP_ABILITY_MISSILE_SHIELD_NAME",
        "TEXT_TOOLTIP_ABILITY_SPOLIER_LOCK_NAME", "TEXT_TOOLTIP_ABILITY_ION_CANON_SHOT_NAME",
        "TEXT_TOOLTIP_ABILITY_DESTROY_PLANET_NAME", "TEXT_TOOLTIP_ABILITY_SENSOR_JAMMING_NAME",
        "TEXT_TOOLTIP_ABILITY_STEALTH_NAME", "TEXT_TOOLTIP_ABILITY_LEECH_SHIELDS_NAME",
        "TEXT_TOOLTIP_ABILITY_BUZZ_DROIDS_NAME", "TEXT_TOOLTIP_ABILITY_SUPER_LASER_NAME",
        "TEXT_TOOLTIP_ABILITY_CLUSTER_BOMB_NAME", "TEXT_TOOLTIP_ABILITY_SPACE_LASER_DEFENSE_NAME",
        "TEXT_TOOLTIP_ABILITY_SPACE_SELF_DESTRUCT_NAME", "TEXT_TOOLTIP_ABILITY_FULL_SALVO_NAME",
        "TEXT_TOOLTIP_ABILITY_DEPLOY_SQUAD_NAME", "TEXT_GAME_DROID_ADVISOR_KEYBOARD", "TEXT_INITIATE_CHAT",
        "TEXT_SCROLL_UP", "TEXT_SCROLL_DOWN", "TEXT_SCROLL_LEFT", "TEXT_SCROLL_RIGHT", "TEXT_CAMERA_RESET",
        "TEXT_CAMERA_CENTER", "TEXT_CAMERA_HOME", "TEXT_TACTICAL_OVERVIEW", "TEXT_CAMERA_TETHER", "TEXT_MOVIE_MODE",
        "TEXT_CINEMATIC_VIEW", "TEXT_SCREEN_SHOT", "TEXT_QUICK_SAVE", "TEXT_QUICK_LOAD", "TEXT_MISSION_HOLOCRON",
        "TEXT_TAUNT_ONE", "TEXT_TAUNT_TWO", "TEXT_TAUNT_THREE", "TEXT_GIVE_CREDITS", "TEXT_TOGGLE_INTERFACE",
        "TEXT_TOGGLE_PLAYER_LIST", "TEXT_TOOLTIP_ABILITY_LUCKY_SHOT_NAME", "TEXT_TOOLTIP_ABILITY_REPLENISH_WINGMEN_NAME",
        "TEXT_TOOLTIP_ABILITY_FORCE_TELEKINESIS_NAME", "TEXT_TOOLTIP_ABILITY_FORCE_WHIRLWIND_NAME",
        "TEXT_TOOLTIP_ABILITY_FORCE_LIGHTNING_NAME", "TEXT_TOOLTIP_ABILITY_AREA_EFFECT_CONVERT_NAME",
        "TEXT_TOOLTIP_ABILITY_TARGETED_INVULNERABILITY_NAME", "TEXT_TOOLTIP_ABILITY_CAPTURE_VEHICLE_NAME",
        "TEXT_TOOLTIP_ABILITY_EJECT_VEHICLE_THIEF_NAME", "TEXT_TOOLTIP_ABILITY_ENERGY_WEAPON_NAME",
        "TEXT_TOOLTIP_ABILITY_HARMONIC_BOMB_NAME", "TEXT_TOOLTIP_ABILITY_WEAKEN_ENEMY_NAME",
        "TEXT_TOOLTIP_ABILITY_INVULNERABILITY_NAME", "TEXT_TOOLTIP_ABILITY_AREA_EFFECT_STUN_NAME",
        "TEXT_TOOLTIP_ABILITY_TARGETED_HACK_NAME", "TEXT_TOOLTIP_ABILITY_TARGETED_REPAIR_NAME",
        "TEXT_TOOLTIP_ABILITY_FLAME_THROWER_NAME", "TEXT_TOOLTIP_ABILITY_HOME_ONE_NAME",
        "TEXT_TOOLTIP_ABILITY_SABER_THROW_NAME", "TEXT_TOOLTIP_ABILITY_FORCE_CLOAK_NAME",
        "TEXT_TOOLTIP_ABILITY_FORCE_CONFUSE_NAME", "TEXT_TOOLTIP_ABILITY_FORCE_SIGHT_NAME",
        "TEXT_TOOLTIP_ABILITY_BERSERKER_NAME", "TEXT_TOOLTIP_ABILITY_RADIOACTIVE_CONTAMINATE_NAME",
        "TEXT_TOOLTIP_ABILITY_INFECTION_NAME", "TEXT_TOOLTIP_ABILITY_DRAIN_LIFE_NAME",
        "TEXT_TOOLTIP_ABILITY_SUMMON_NAME", "TEXT_TOOLTIP_ABILITY_BLAST_NAME", "TEXT_TOOLTIP_ABILITY_SHIELD_FLARE_NAME",
        "TEXT_TOOLTIP_ABILITY_STUN_NAME", "TEXT_TOOLTIP_ABILITY_TACTICAL_BRIBE_NAME",
        "TEXT_TOOLTIP_ABILITY_FULL_SALVO_NAME", "TEXT_TOOLTIP_ABILITY_SENSOR_JAMMING_NAME"};
    if (slot >= 123 && slot < kOriginalHotkeySlots) slot = static_cast<uint16_t>((slot - 123) % 10);
    return slot < 123 ? kIds[slot] : nullptr;
}

namespace {
// The key names of FUN_1400aa720 (TEXT_KEY_*) with retail's English text, by virtual key.
struct KeyName {
    int32_t vk;
    const char* key;
    const char32_t* english;
};
constexpr KeyName kKeyNames[] = {
    {0x08, "TEXT_KEY_BACKSPACE", U"Backspace"}, {0x09, "TEXT_KEY_TAB", U"Tab"},           {0x0D, "TEXT_KEY_ENTER", U"Enter"},
    {0x14, "TEXT_KEY_CAPITAL", U"Caps Lock"},    {0x20, "TEXT_KEY_SPACE", U"Space"},       {0x21, "TEXT_KEY_PAGE_UP", U"Page Up"},
    {0x22, "TEXT_KEY_PAGE_DOWN", U"Page Down"},  {0x23, "TEXT_KEY_END", U"End"},           {0x24, "TEXT_KEY_HOME", U"Home"},
    {0x25, "TEXT_KEY_LEFT_ARROW", U"Left"},      {0x26, "TEXT_KEY_UP_ARROW", U"Up"},       {0x27, "TEXT_KEY_RIGHT_ARROW", U"Right"},
    {0x28, "TEXT_KEY_DOWN_ARROW", U"Down"},      {0x2D, "TEXT_KEY_INSERT", U"Insert"},     {0x2E, "TEXT_KEY_DELETE", U"Delete"},
    {0x6A, "TEXT_KEY_MULTIPLY", U"Multiply"},    {0x6B, "TEXT_KEY_ADD", U"Add"},           {0x6C, "TEXT_KEY_SEPERATOR", U"Separate"},
    {0x6D, "TEXT_KEY_SUBTRACT", U"Subtract"},    {0x6E, "TEXT_KEY_DECIMAL", U"Decimal"},   {0x6F, "TEXT_KEY_DIVIDE", U"Divide"},
    {0x90, "TEXT_KEY_NUMLOCK", U"Numlock"},      {0x91, "TEXT_KEY_SCROLL", U"Scrlk"},
};
}  // namespace

std::u32string hotkey_label(const HotkeyBinding& b, const TextDatabase* text) {
    if (b.key < 0) return text_or_port(text, "TEXT_KEY_UNDEFINED", U"Not Set!");
    std::u32string s;
    if (b.mod == HotkeyMod::Shift) s = text_or_port(text, "TEXT_KEY_SHIFT_MODIFIER", U"Shift + ");
    if (b.mod == HotkeyMod::Ctrl) s = text_or_port(text, "TEXT_KEY_CTRL_MODIFIER", U"Ctrl + ");
    if (b.mod == HotkeyMod::Alt) s = text_or_port(text, "TEXT_KEY_ALT_MODIFIER", U"Alt + ");
    // A port string (no retail key): pseudo-localised with the table, as written without one.
    const auto port_only = [text](const std::u32string& english) { return text ? text->port_text(english) : english; };
    const int32_t k = b.key;
    char text_key[24];  // a TEXT_KEY_* name built from the key code
    if ((k >= '0' && k <= '9') || (k >= 'A' && k <= 'Z')) return s + static_cast<char32_t>(k);
    if (k >= 0x70 && k <= 0x87) {  // TEXT_KEY_F1 .. TEXT_KEY_F24
        std::snprintf(text_key, sizeof text_key, "TEXT_KEY_F%d", k - 0x6F);
        return s + text_or_port(text, text_key, ascii32("F" + std::to_string(k - 0x6F)));
    }
    if (k >= 0x60 && k <= 0x69) {  // TEXT_KEY_NUMPAD_0 .. _9
        std::snprintf(text_key, sizeof text_key, "TEXT_KEY_NUMPAD_%d", k - 0x60);
        return s + text_or_port(text, text_key, ascii32("Numpad " + std::to_string(k - 0x60)));
    }
    for (const KeyName& n : kKeyNames)
        if (n.vk == k) return s + text_or_port(text, n.key, n.english);
    // [port-text-begin: keys FUN_1400aa720 has no name for (TEXT_KEY_ESCAPE exists but the builder does not reference it)]
    const char32_t* port = nullptr;
    switch (k) {
        case 0x13: port = U"Pause"; break;
        case 0x1B: port = U"Esc"; break;
        case vk::kWheelUp: port = U"Mouse Wheel Up"; break;
        case vk::kWheelDown: port = U"Mouse Wheel Down"; break;
        default: break;
    }
    // [port-text-end]
    if (port) return s + port_only(port);
    // The OEM symbol keys: the character itself.
    switch (k) {
        case 0xBA: return s + U";";
        case 0xBB: return s + U"=";
        case 0xBC: return s + U",";
        case 0xBD: return s + U"-";
        case 0xBE: return s + U".";
        case 0xBF: return s + U"/";
        case 0xC0: return s + U"`";
        case 0xDB: return s + U"[";
        case 0xDC: return s + U"\\";
        case 0xDD: return s + U"]";
        case 0xDE: return s + U"'";
        default: break;
    }
    return s + port_only(ascii32("Key " + std::to_string(k)));  // [port-text: a key with no retail name]
}

// ---- Campaign menu -------------------------------------------------------------------------------------------
CampaignMenu build_campaign_menu(std::span<const data::CampaignDef* const> sorted) {
    CampaignMenu m;
    auto add = [](std::vector<CampaignSetInfo>& list, const data::CampaignDef& c, const std::string& set,
                  const std::string& faction, bool custom) {
        CampaignSetInfo* s = nullptr;
        for (CampaignSetInfo& e : list)
            if (ascii_iequals(e.set, set)) s = &e;
        if (!s) {
            CampaignSetInfo n;
            n.set = set;
            n.text_id = trimmed(c.text_id);
            n.description_text = trimmed(c.description_text);
            n.sort_order = c.sort_order;
            n.custom = custom;
            list.push_back(std::move(n));
            s = &list.back();
        }
        for (const CampaignChoice& f : s->factions)
            if (ascii_iequals(f.faction, faction)) return;  // first campaign of a faction wins
        // mcx4 t19 (MCX5_RE_ANSWERS Q3.1 [H]): int fields (code 0x6), the campaign ctor's 1 / 5 when absent (0x4ae307 /
        // 0x4ae311); no FoC campaign sets them.
        const auto int_field = [&c](std::string_view tag, int32_t fallback) {
            const std::string t = trimmed(c.raw_value(tag));
            if (t.empty()) return fallback;
            char* end = nullptr;
            const long v = std::strtol(t.c_str(), &end, 10);
            return end == t.c_str() ? fallback : static_cast<int32_t>(v);
        };
        s->factions.push_back({c.name, faction, int_field("Min_Custom_Tech_Level", 1), int_field("Max_Custom_Tech_Level", 5)});
    };
    // bool fields (code 0x0: "1" or a first Y / T; the last entry wins), `fallback` when absent.
    const auto bool_field = [](const data::CampaignDef& c, std::string_view tag, bool fallback) {
        bool b = fallback;
        for (std::string_view v : c.raw_values(tag)) {
            const std::string t = trimmed(v);
            b = t == "1" || (!t.empty() && (t[0] == 'Y' || t[0] == 'y' || t[0] == 'T' || t[0] == 't'));
        }
        return b;
    };
    for (const data::CampaignDef* c : sorted) {
        if (!c) continue;
        const std::string faction = trimmed(c->starting_active_player);
        if (faction.empty()) continue;  // multiplayer sets
        if (bool_field(*c, "Is_Multiplayer", false)) continue;  // +0xC8
        std::string set = trimmed(c->campaign_set);
        if (set.empty()) set = c->name;
        const std::string cs = trimmed(c->raw_value("Supports_Custom_Settings"));
        const bool custom = ascii_iequals(cs, "true") || ascii_iequals(cs, "yes") || cs == "1";
        // mcx4 t07 (legacy docs/re/MCX4_RE_ANSWERS_GALACTIC.md Q7.3): Is_Listed (ctor true; bool code 0x0: "1" or a first Y / T)
        // false hides the campaign from the setup-screen lists (0x478f90 with listed_only, 0xfb950) - here the custom
        // (conquest) list. Retail's tutorial chooser does not filter on it, and its story campaigns (all Is_Listed false
        // in FoC) are started by name, so the story and tutorial lists keep them.
        const bool listed = bool_field(*c, "Is_Listed", true);
        // IDD_SELECT_TUTORIAL_DIALOG's opener (0xe4300 [H]) lists the single-player campaigns 0x478f90 returns (one per
        // Campaign_Set) whose Tutorial bool (+0x260, code 0x0) is set. FoC's tutorials all set it; Thrawn's Revenge's
        // GCMenu_Rebel (set GCMenu) sets it too: the mod's Galactic Conquest button is IDC_MAIN_MENU_TUTORIAL.
        if (bool_field(*c, "Tutorial", false)) {  // [port-text: an XML tag name, not shown]
            add(m.tutorials, *c, set, faction, custom);
            continue;
        }
        if (listed) add(m.custom, *c, set, faction, custom);  // #695: whatever Supports_Custom_Settings says
        if (!custom) add(m.story, *c, set, faction, custom);
    }
    return m;
}

Vec2f galactic_map_dot(float x, float y) {
    const float fx = std::clamp((x + 220.0f) / 440.0f, 0.0f, 1.0f), fy = std::clamp((y + 260.0f) / 520.0f, 0.0f, 1.0f);
    return {fx, 1.0f - fy};
}

CampaignMenu build_campaign_menu(const data::GameDatabase& db) {
    const std::vector<const data::CampaignDef*> sorted = db.campaigns_by_sort_order();
    CampaignMenu m = build_campaign_menu(std::span<const data::CampaignDef* const>(sorted));
    // #1032 (0x102c50 [H]): the campaign the row names, its <Locations> whose type has the PLANET behaviour (0x370320(type,
    // 3)), each at its Galactic_Position. [M] the row's campaign is the set's first in the list order (factions[0]).
    const data::PlanetTypes& planets = db.planets();
    const auto fill = [&](std::vector<CampaignSetInfo>& list) {
        for (CampaignSetInfo& s : list) {
            if (s.factions.empty()) continue;
            const auto c = std::find_if(sorted.begin(), sorted.end(),
                                        [&](const data::CampaignDef* d) { return d && d->name == s.factions[0].campaign; });
            if (c == sorted.end()) continue;
            for (const std::string& loc : (*c)->locations) {
                const uint32_t p = planets.find(trimmed(loc));
                if (p == kInvalidPlanet || !(planets.flags[p] & kPlanetHasPlanetBehavior)) continue;
                s.map_dots.push_back(galactic_map_dot(planets.position[p].x, planets.position[p].y));
            }
        }
    };
    fill(m.custom);
    fill(m.story);
    fill(m.tutorials);
    return m;
}

// ---- FrontEnd ------------------------------------------------------------------------------------------------
void FrontEnd::init(GuiManager& gui, CampaignMenu menu, MenuProviders providers) {
    gui_ = &gui;
    // #1625 (GC dialog 0xfbe26, comparator 0x104510): Sort_Order, then the displayed title compared
    // case-insensitively as UTF-8. Keep each set together so the selected index still names its factions and map.
    const auto title = [this](const CampaignSetInfo& s) {
        return ascii_lower(utf32_to_utf8(text(s.text_id.empty() ? s.set : s.text_id)));
    };
    std::stable_sort(menu.custom.begin(), menu.custom.end(), [&](const CampaignSetInfo& a, const CampaignSetInfo& b) {
        if (a.sort_order != b.sort_order) return a.sort_order < b.sort_order;
        return title(a) < title(b);
    });
    menu_ = std::move(menu);
    p_ = std::move(providers);
}

std::u32string FrontEnd::text(std::string_view key) const { return gui_->caption_text(key); }

std::u32string FrontEnd::text_or(std::string_view key, std::u32string fallback) const {
    if (gui_->text_db() && gui_->text_db()->find(key)) return gui_->caption_text(key);
    return gui_->port_text(fallback);
}

std::string faction_label_key(const TextDatabase& text, std::string_view faction, std::string_view text_id,
                              std::span<const SkirmishFaction> alternatives) {
    if (!text_id.empty() && text.find(text_id)) return std::string(text_id);
    for (const SkirmishFaction& f : alternatives)
        if (ascii_iequals(f.name, faction) && !f.text_id.empty() && text.find(f.text_id)) return f.text_id;
    const std::string key = "TEXT_FACTION_" + ascii_upper(faction);
    return text.find(key) ? key : std::string{};
}

std::pair<std::u32string, Rgba8> chart_faction(const TextDatabase& text, std::string_view name, std::string_view text_id,
                                              std::string_view color, Rgba8 fallback) {
    const auto key = faction_label_key(text, name, text_id);
    const auto* label = key.empty() ? nullptr : text.find(key);
    if (const auto rgb = data::xml_color_bytes(color, data::ColorChannels::Rgb)) {
        const auto byte = [](float v) { return static_cast<uint8_t>(std::lround(v)); };
        fallback = {byte((*rgb)[0]), byte((*rgb)[1]), byte((*rgb)[2]), 255};
    }
    return {label ? utf16_to_utf32(*label) : utf8_to_utf32(name), fallback};
}

std::u32string FrontEnd::faction_label(std::string_view faction) const {
    if (gui_->text_db()) {
        const std::string tid = p_.faction_text_id ? p_.faction_text_id(faction) : std::string{};
        const std::string key = faction_label_key(*gui_->text_db(), faction, tid, p_.skirmish_factions);
        if (!key.empty()) return gui_->caption_text(key);
    }
    return ascii32(faction);
}

std::string FrontEnd::top() const {
    if (!gui_ || gui_->open_count() == 0) return {};
    return gui_->open_names().back();
}

GuiDialog* FrontEnd::push(std::string_view dialog) {
    GuiDialog* d = gui_->open(dialog);
    if (d) setup(*d);
    return d;
}

void FrontEnd::go(std::string_view dialog) {
    const std::string t = top();
    if (!t.empty()) {
        gui_->close(t);
        if (ascii_iequals(t, kSave)) saves_.on_save_closed(*this);
    }
    push(dialog);
}

void FrontEnd::pop() {
    const std::string t = top();
    if (!t.empty()) {
        gui_->close(t);
        if (ascii_iequals(t, kSave)) saves_.on_save_closed(*this);
    }
}

void FrontEnd::show_main_menu() {
    in_game_ = false;
    gui_->close_all();
    saves_.on_save_closed(*this);
    gui_->set_backdrop("MenuBack_overlay.tga");  // [port] the front end's 2D backdrop
    push(kMain);
}

void FrontEnd::show_skirmish_setup() { go(kSkirmish); }

void FrontEnd::show_pause_menu() {
    in_game_ = true;
    gui_->set_backdrop({});
    if (!gui_->find(kPause)) push(kPause);
}

void FrontEnd::close_pause_menu() {
    // Everything opened from the pause menu sits above it; #1095: its quit question replaces it.
    if (question_ == Question::Main && gui_->find(kQuit)) {
        gui_->close(kQuit);
        question_ = Question::None;
    }
    while (gui_->find(kPause)) pop();
}

// #1095: the quit question asked from the menu stands in for it (the menu is hidden, the game stays paused).
bool FrontEnd::pause_menu_open() const {
    return gui_ && (gui_->find(kPause) != nullptr || (question_ == Question::Main && gui_->find(kQuit) != nullptr));
}

// #452: FoC's campaign, when the data has both its dialog and the campaign. [port] (docs/DECISIONS.md "Front-end and skirmish
// choices", New Campaign) data without them (EaW, whose GUIDialogs.rc also has an IDD_MAIN_CAMPAIGN_DIALOG, and mods)
// keep the story-set list IDD_CAMPAIGN_SELECTION_DIALOG.
const CampaignChoice* FrontEnd::main_campaign() const {
    if (!gui_ || !gui_->has_dialog(kMainCampaign)) return nullptr;
    for (const CampaignSetInfo& s : menu_.story)
        for (const CampaignChoice& c : s.factions)
            if (ascii_iequals(c.campaign, kMainCampaignName)) return &c;
    return nullptr;
}
int32_t FrontEnd::difficulty_of(const GuiDialog& d) const {
    if (const GuiControl* s = d.get("IDC_CAMPAIGN_DIFFICULTY_SLIDER")) return s->value;
    for (int32_t i = 0; i < 3; ++i) {
        for (const char* r : {kCustomDifficulty[i], option::kDifficulty.radios[i]})
            if (const GuiControl* c = d.get(r); c && c->checked) return i;
    }
    return 1;
}

// ---- advanced game options ----
TechSliderRange tech_slider_range(const CampaignChoice& c, int32_t adjustment) {
    TechSliderRange r;
    r.adjustment = adjustment;
    r.lo = c.min_custom_tech - adjustment;
    r.hi = std::max(r.lo, c.max_custom_tech - adjustment);
    return r;
}

float scroll_speed_option_from_slider(int32_t slider) {
    const int32_t v = std::clamp(slider, 0, 100);
    constexpr int32_t d = kDefaultScrollSpeedSlider;
    if (v <= d) return static_cast<float>(v) / static_cast<float>(d);
    return 1.0f + 2.0f * static_cast<float>(v - d) / static_cast<float>(100 - d);
}

// [port: Gabriel 2026-11-13] multiplayer is out of scope: the main menu's IDC_MAIN_MENU_MULTIPLAYER is hidden and the
// column closes up - each button below it (same width, larger .rc y: Load Game, Options, Exit) takes the slot of the
// button above it, so the FoC column and EaW's staggered one both keep their spacing.
void FrontEnd::close_multiplayer_gap(GuiDialog& d) {
    const int32_t mp = d.find("IDC_MAIN_MENU_MULTIPLAYER");
    if (mp < 0) return;
    GuiControl& mpc = d[static_cast<size_t>(mp)];
    mpc.visible = false;
    if (!mpc.def) return;
    const RcControl& m = *mpc.def;
    std::vector<size_t> below;
    for (size_t i = 0; i < d.size(); ++i) {
        const RcControl* c = d[i].def;
        if (!c || static_cast<int32_t>(i) == mp || c->y <= m.y || d[i].type != GuiGadgetType::PushButton) continue;
        if (c->w < m.w - 4 || c->w > m.w + 4) continue;  // logos / credits are not in the column
        below.push_back(i);
    }
    std::sort(below.begin(), below.end(), [&](size_t a, size_t b) { return d[a].def->y < d[b].def->y; });
    const RcControl* prev = &m;
    for (const size_t i : below) {
        const RcControl& c = *d[i].def;
        d[i].offset = Vec2f{static_cast<float>(prev->x - c.x), static_cast<float>(c.y - prev->y)};  // +Y up
        prev = &c;
    }
}

FrontEnd::Screen* FrontEnd::screen(std::string_view n) {
    if (skirmish_.handles(n)) return &skirmish_;
    if (saves_.handles(n)) return &saves_;
    if (video_.handles(n)) return &video_;
    if (keyboard_.handles(n)) return &keyboard_;
    if (campaign_.handles(n)) return &campaign_;
    if (options_.handles(n)) return &options_;
    if (mods_.handles(n)) return &mods_;
    if (benchmark_.handles(n)) return &benchmark_;
    return nullptr;
}

int32_t FrontEnd::skirmish_map_row(std::string_view map) const {
    return skirmish_.skirmish_map_row(map);
}

int32_t FrontEnd::skirmish_game_type_row(int32_t type) const {
    return skirmish_.skirmish_game_type_row(type);
}

int32_t FrontEnd::staging_faction_row() const {
    const GuiDialog* d = gui_ ? gui_->find(kCustomStaging) : nullptr;
    const CampaignSetInfo* s = d ? campaign_.staged_set(*this, *d) : nullptr;
    if (!s || s->factions.empty()) return -1;
    for (size_t i = 0; i < p_.skirmish_factions.size(); ++i)
        if (ascii_iequals(p_.skirmish_factions[i].name, s->factions[0].faction)) return static_cast<int32_t>(i);
    return -1;
}

int32_t FrontEnd::skirmish_colour(int32_t slot) const {
    return skirmish_.skirmish_colour(slot);
}

void FrontEnd::refresh_saves() {
    saves_.refresh_saves(*this);
}

void FrontEnd::set_save_eligibility(SaveEligibilityStatus status) {
    saves_.set_eligibility(*this, std::move(status));
}

void FrontEnd::set_mod_report(std::string_view id, std::vector<std::u32string> lines) {
    mods_.set_mod_report(*this, id, std::move(lines));
}

void FrontEnd::set_bench_results(std::vector<std::u32string> lines) {
    benchmark_.set_bench_results(*this, std::move(lines));
}

void FrontEnd::setup(GuiDialog& d) {
    const std::string_view n = d.name();
    if (Screen* current = screen(n)) return current->setup(*this, d);
    if (ascii_iequals(n, kMain)) {
        d.show("IDC_MAIN_MENU_PLAY_DEMO", p_.demo);
        d.show("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES", !p_.demo);
        close_multiplayer_gap(d);
    } else if (ascii_iequals(n, kOptions) || ascii_iequals(n, kInGameOptions)) {
        // [port: Gabriel] the hidden Mods / Network slot opens the camera controls dialog when it is merged.
        const bool main = ascii_iequals(n, kOptions);
        const char* video = main ? "IDC_MAIN_OPTIONS_VIDEO" : "IDC_IN_GAME_OPTIONS_VIDEO";
        const char* slot = !main ? "IDC_IN_GAME_OPTIONS_NETWORK"
                           : d.get("IDC_MAIN_OPTIONS_MODS") ? "IDC_MAIN_OPTIONS_MODS"
                                                            : "IDC_MAIN_OPTIONS_NETWORK";  // EaW's dialog (Thrawn's Revenge)
        const bool port = gui_->has_dialog(kPortControlsDialog);
        d.show(slot, port);
        if (port) {
            d.set_text(slot, gui_->port_text(U"Camera Controls"));
            if (GuiControl* c = d.get(slot)) c->skin_id = video;  // #1523: match neighboring Options buttons (Display)
        }
        // [port: Gabriel] Display / Graphics split: Video is Display; the Graphics button under it opens the advanced dialog.
        const char* graphics = main ? "IDC_PORT_MAIN_OPTIONS_GRAPHICS" : "IDC_PORT_IN_GAME_OPTIONS_GRAPHICS";
        if (GuiControl* gc = d.get(graphics)) {
            d.set_text(video, gui_->port_text(U"Display"));
            d.set_text(graphics, gui_->port_text(U"Graphics"));
            gc->skin_id = video;  // #1523: match neighboring Options buttons (Display)
            for (const ButtonMove& m : main ? std::span<const ButtonMove>(kMainOptionsMoves) : std::span<const ButtonMove>(kInGameOptionsMoves))
                if (GuiControl* c = d.get(m.id)) c->offset.y = m.up;
        }
    } else if (ascii_iequals(n, kQuit) || (ascii_iequals(n, kSuggestBox) && question_ == Question::SuggestTutorial)) {
        const bool overwrite = question_ == Question::Overwrite, del = question_ == Question::Delete;
        const bool rebind = question_ == Question::Rebind, suggest = question_ == Question::SuggestTutorial;
        d.set_text("IDC_CAPTION", overwrite ? text_or("TEXT_SAVE_CONFIRM", U"Overwrite Save Game?")
                                  : del     ? text_or("TEXT_DELETE_CONFIRM", U"Delete saved game?")
                                  : rebind  ? text_or("TEXT_KEYBOARD_OPTIONS", U"Keyboard")
                                  : suggest ? text_or("TEXT_SUGGEST_TUTORIAL", U"Would you like to play the tutorial first?")
                                  : question_ == Question::Main
                                      ? text_or("TEXT_QUIT_SURE", U"Quit Current Game?")  // #1095 (exe key [H], capture [M])
                                      : text("TEXT_BUTTON_QUIT_GAME"));
        d.set_text("IDC_DIALOG_BOX_BUTTON_LEFT", rebind ? text_or("TEXT_BUTTON_OK", U"OK") : text("TEXT_BUTTON_YES"));
        d.set_text("IDC_DIALOG_BOX_BUTTON_RIGHT", rebind ? text_or("TEXT_BUTTON_CANCEL", U"Cancel") : text("TEXT_BUTTON_NO"));
        for (const char* u : {"IDC_USER_TEXT_STRING_1", "IDC_USER_TEXT_STRING_2", "IDC_USER_TEXT_STRING_3"}) d.show(u, false);
        // #1036 [port]: in the wide box the one-line caption reaches down over the (hidden) user lines to just above the
        // buttons, so a long question word-wraps inside the box (a static at least two lines tall wraps), as retail's
        // capture shows it.
        GuiControl* cap = d.get("IDC_CAPTION");
        const GuiControl* yes = d.get("IDC_DIALOG_BOX_BUTTON_LEFT");
        if (suggest && ascii_iequals(n, kSuggestBox) && cap && cap->def && yes && yes->def && cap->def->h > 0 &&
            yes->def->y - 4 > cap->def->y + cap->def->h)
            cap->scale.y = static_cast<float>(yes->def->y - 4 - cap->def->y) / static_cast<float>(cap->def->h);
        if (overwrite || del) saves_.describe_request(d);
        if (rebind) keyboard_.describe_conflict(*this, d);
    } else if (ascii_iequals(n, kPause)) {
        // #1095: the shipped layout's empty row between Options and Quit Game stays, as retail draws it (GUIDialogs.rc has
        // no control there [H]; retail capture [M]).
        d.enable("IDC_SAVE_GAME", in_game_);
    }
}

void FrontEnd::on_cancel(const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog;
    if (ascii_iequals(n, kMain)) return;  // Esc on the main menu does nothing [port]
    if (ascii_iequals(n, kPause)) {
        close_pause_menu();
        out.push_back(act(MenuAction::Kind::ResumeGame));
        return;
    }
    if (ascii_iequals(n, kOptions)) {
        go(kMain);
        return;
    }
    if (ascii_iequals(n, kQuit) && question_ == Question::Rebind) {  // Esc = Cancel: keep editing
        question_ = Question::None;
        keyboard_.confirm(*this, false);
    }
    // #452 [port] (docs/DECISIONS.md "Front-end and skirmish choices", New Campaign) Esc on the tutorial question closes it
    // (back to the single player menu); it was asked, so it is not asked again.
    const bool suggest = question_ == Question::SuggestTutorial && (ascii_iequals(n, kQuit) || ascii_iequals(n, kSuggestBox));
    if (suggest) question_ = Question::None;
    // Any other dialog is not the front end's: its owner answers Esc (GameScreens, InfoScreens), or nobody does. Closed here, a
    // loaded battle never got its Begin (#1104) and the battle results never their Continue (#2272).
    if (!suggest && !ascii_iequals(n, kQuit) && !ascii_iequals(n, kInGameOptions)) return;
    pop();  // back to what opened it
    if (ascii_iequals(n, kQuit)) back_to_pause_menu();  // #1095: Esc = No
}

void FrontEnd::on_click(const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog, c = e.control;
    auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
    if (ascii_iequals(n, kMain)) {
        if (is("IDC_MAIN_MENU_TUTORIAL")) go(kTutorial);
        else if (is("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES") || is("IDC_MAIN_MENU_PLAY_DEMO")) go(kSingle);
        else if (is("IDC_LOAD_GAME_MAIN")) push(kLoad);
        else if (is("IDC_OPTIONS")) go(kOptions);
        else if (is("IDC_MENU_CREDITS")) out.push_back(act(MenuAction::Kind::ShowCredits));
        else if (is("IDC_MAIN_MENU_EXIT2")) {
            question_ = Question::Exit;
            push(kQuit);
        }
    } else if (ascii_iequals(n, kOptions) || ascii_iequals(n, kInGameOptions)) {
        if (is("IDC_MAIN_OPTIONS_AUDIO") || is("IDC_IN_GAME_OPTIONS_AUDIO")) push(kAudio);
        else if (is("IDC_MAIN_OPTIONS_VIDEO") || is("IDC_IN_GAME_OPTIONS_VIDEO")) push(kVideo);  // Display
        else if (is("IDC_PORT_MAIN_OPTIONS_GRAPHICS") || is("IDC_PORT_IN_GAME_OPTIONS_GRAPHICS")) push(kAdvancedVideo);  // [port: Gabriel]
        else if (is("IDC_MAIN_OPTIONS_GAMEPLAY") || is("IDC_IN_GAME_OPTIONS_GAMEPLAY")) push(kGameplay);
        else if (is("IDC_MAIN_OPTIONS_KEYBOARD") || is("IDC_IN_GAME_OPTIONS_KEYBOARD")) {
            keyboard_.open(*this, false);
        } else if (is("IDC_MAIN_OPTIONS_MODS") || is("IDC_MAIN_OPTIONS_NETWORK") || is("IDC_IN_GAME_OPTIONS_NETWORK")) {  // [port: Gabriel]
            keyboard_.open(*this, true);
        } else if (is("IDC_OK_MAIN")) go(kMain);
        else if (is("IDC_OK_IN_GAME")) pop();
        else if (is("IDC_MENU_CREDITS")) out.push_back(act(MenuAction::Kind::ShowCredits));
    } else if (ascii_iequals(n, kPause)) {
        if (is("IDC_SAVE_GAME")) push(kSave);
        else if (is("IDC_LOAD_GAME")) push(kLoad);
        else if (is("IDC_INGAME_OPTIONS")) push(kInGameOptions);
        else if (is("IDC_GAME_OPTIONS_QUIT")) {
            // #1095 (retail capture [M]): the Esc menu goes away while "Quit Current Game?" is up; No / Esc bring it back.
            question_ = Question::Main;
            go(kQuit);
        } else if (is("IDC_GAME_OPTIONS_RESUME")) {
            close_pause_menu();
            out.push_back(act(MenuAction::Kind::ResumeGame));
        }
    } else if (ascii_iequals(n, kQuit) || (ascii_iequals(n, kSuggestBox) && question_ == Question::SuggestTutorial)) {
        if (question_ == Question::Rebind && (is("IDC_DIALOG_BOX_BUTTON_LEFT") || is("IDC_DIALOG_BOX_BUTTON_RIGHT"))) {
            pop();
            keyboard_.confirm(*this, is("IDC_DIALOG_BOX_BUTTON_LEFT"));
            question_ = Question::None;
        } else if ((is("IDC_DIALOG_BOX_BUTTON_LEFT") || is("IDC_DIALOG_BOX_BUTTON_RIGHT")) && question_ == Question::SuggestTutorial) {
            const bool yes = is("IDC_DIALOG_BOX_BUTTON_LEFT");  // #452: Yes the tutorial list, No the campaign dialog
            pop();
            question_ = Question::None;
            go(yes ? kTutorial : kMainCampaign);
        } else if (is("IDC_DIALOG_BOX_BUTTON_LEFT")) {
            pop();
            if (question_ == Question::Overwrite || question_ == Question::Delete) {  // N1 / t09: the confirmed save request
                saves_.confirm(*this, question_, out);
                question_ = Question::None;
            } else {
                out.push_back(act(question_ == Question::Exit ? MenuAction::Kind::ExitGame : MenuAction::Kind::QuitToMainMenu));
                if (question_ == Question::Main) question_ = Question::None;
            }
        } else if (is("IDC_DIALOG_BOX_BUTTON_RIGHT")) {
            pop();
            back_to_pause_menu();
        }
    }
}

// #1095 [inferred] (retail capture: the menu is gone while the question is up): No / Esc on "Quit Current Game?" reopen
// the Esc menu it was asked from.
void FrontEnd::back_to_pause_menu() {
    if (question_ != Question::Main) return;
    question_ = Question::None;
    if (in_game_ && !gui_->find(kPause)) push(kPause);
}

void FrontEnd::update(std::span<const GuiEvent> events, const InputFrame& raw, std::vector<MenuAction>& out) {
    if (!gui_) return;
    if (saves_.save_open_ && !gui_->find(kSave)) saves_.on_save_closed(*this);
    video_.tick(*this, raw.time, out);
    keyboard_.capture(*this, raw);
    for (const GuiEvent& e : events) {
        if (Screen* current = screen(e.dialog)) {
            current->event(*this, e, out);
            continue;
        }
        switch (e.kind) {
            case GuiEvent::Kind::Clicked: on_click(e, out); break;
            case GuiEvent::Kind::Cancel: on_cancel(e, out); break;
            default: break;
        }
    }
    video_.observe_actions(out);
}

}  // namespace alamo::ui
