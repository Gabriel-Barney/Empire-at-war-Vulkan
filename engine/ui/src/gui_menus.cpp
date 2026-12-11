#include "alamo/ui/gui_menus.hpp"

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
#include "alamo/ui/load_screen.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

namespace {

std::string trimmed(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

// legacy docs/re/UI.md 9.4: a map without a name key lists as its file name, directory and ".TED" dropped, cut to 22 characters + "..." when
// longer than 25.
std::string map_file_label(std::string_view map) {
    if (const size_t s = map.find_last_of("\\/"); s != std::string_view::npos) map.remove_prefix(s + 1);
    if (map.size() >= 4 && ascii_iequals(map.substr(map.size() - 4), ".TED")) map.remove_suffix(4);
    if (map.size() > 25) return std::string(map.substr(0, 22)) + "...";
    return std::string(map);
}

constexpr const char* kMain = "IDD_MAIN_MENU_DIALOG";
constexpr const char* kSingle = "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG";
constexpr const char* kCampaignSelect = "IDD_CAMPAIGN_SELECTION_DIALOG";
// #452 (docs/re/SINGLE_PLAYER_DIALOGS.md "IDD_MAIN_CAMPAIGN_DIALOG" [H]): FoC's New Campaign dialog and the campaign its
// Start looks up (0xc5250).
constexpr const char* kMainCampaign = "IDD_MAIN_CAMPAIGN_DIALOG";
// [name-ok-begin: retail hard-code, docs/re/SINGLE_PLAYER_DIALOGS.md 0xc5250 [H] (the campaign IDC_MAIN_CAMPAIGN_START starts)]
constexpr const char* kMainCampaignName = "Full_Story_Campaign_Underworld";
// [name-ok-end]
constexpr const char* kCustomStaging = "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG";
constexpr const char* kAdvanced = "IDD_CAMPAIGN_ADVANCED_OPTIONS_DIALOG";
constexpr const char* kSkirmishAdvanced = "IDD_INTERNET_STAGING_DIALOG_ADVANCED_SKIRMISH_OPTIONS";  // skm1 t02 (0xea8d0)
constexpr const char* kSkirmish = "IDD_SKIRMISH_STAGING_DIALOG";
constexpr const char* kTutorial = "IDD_SELECT_TUTORIAL_DIALOG";
constexpr const char* kOptions = "IDD_MAIN_OPTIONS_DIALOG";
constexpr const char* kInGameOptions = "IDD_IN_GAME_OPTIONS_DIALOG";
constexpr const char* kAudio = "IDD_AUDIO_OPTIONS_DIALOG";
constexpr const char* kVideo = "IDD_VIDEO_OPTIONS_DIALOG";
constexpr const char* kAdvancedVideo = "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG";
// [port: Gabriel] each detail option the shipped dialog has as a 0..100 slider is a list of named levels (LevelChoice); the
// shipped slider and the Low / High captions at its ends are hidden, the port's list takes its place.
// The Graphics dialog packs the rows closer (Detail Level above, Anti-Aliasing below): each shipped row title follows its list.
struct AdvLevel {
    const char* slider;
    const char* combo;
    const char* label;  // the shipped row title
    int32_t AdvancedVideoSettings::*field;
    std::span<const LevelChoice> choices;
};
constexpr AdvLevel kAdvLevels[] = {
    {"IDC_PARTICLE_DETAIL_SLIDER", "IDC_PORT_PARTICLE_DETAIL", "IDC_PARTICLE_DETAIL", &AdvancedVideoSettings::particle, kLevels4},
    {"IDC_MESH_DETAIL_SLIDER", "IDC_PORT_MESH_DETAIL", "IDC_MESH_DETAIL", &AdvancedVideoSettings::mesh, kLevels4},
    {"IDC_TEXTURE_MIP_DETAIL_SLIDER", "IDC_PORT_TEXTURE_DETAIL", "IDC_TEXTURE_MIP_LEVEL", &AdvancedVideoSettings::texture, kTextureChoices},
    {"IDC_WATER_DETAIL_SLIDER", "IDC_PORT_WATER_DETAIL", "IDC_WATER_DETAIL_LEVEL", &AdvancedVideoSettings::water, kLevels3},
    {"IDC_SHADER_DETAIL_SLIDER", "IDC_PORT_SHADER_DETAIL", "IDC_SHADER_DETAIL_LEVEL", &AdvancedVideoSettings::shader, kLevels4},
    {"IDC_SHADOW_DETAIL_SLIDER", "IDC_PORT_SHADOW_DETAIL", "IDC_SHADOW_DETAIL", &AdvancedVideoSettings::shadow, kShadowChoices},
    {"IDC_ENVIRONMENT_DETAIL_SLIDER", "IDC_PORT_ENVIRONMENT_DETAIL", "IDC_ENVIRONMENT_DETAIL_TEXT", &AdvancedVideoSettings::environment, kLevels4},
};
// [port: Gabriel] Display / Graphics split (2026-11-13): the options menus get a Graphics button under Video (renamed
// Display); the buttons below it move down one row. Main options: rows 36 units apart already. In-game options: the
// seven buttons are re-spaced 36 apart in the shipped dialog's height (Audio at 60, Back at 275 stay).
struct ButtonMove {
    const char* id;
    float up;  // canvas units, + = up
};
// EaW's main options dialog (Thrawn's Revenge ships it) has IDC_MAIN_OPTIONS_NETWORK where FoC has IDC_MAIN_OPTIONS_MODS
// (265, 598): it moves too, or the Graphics button lands on it.
constexpr ButtonMove kMainOptionsMoves[] = {{"IDC_MAIN_OPTIONS_MODS", -36.0f},     {"IDC_MAIN_OPTIONS_NETWORK", -36.0f},
                                            {"IDC_MAIN_OPTIONS_KEYBOARD", -36.0f}, {"IDC_MAIN_OPTIONS_GAMEPLAY", -36.0f},
                                            {"IDC_OK_MAIN", -36.0f}};
constexpr ButtonMove kInGameOptionsMoves[] = {{"IDC_IN_GAME_OPTIONS_VIDEO", 7.0f},
                                              {"IDC_IN_GAME_OPTIONS_NETWORK", -22.0f},
                                              {"IDC_IN_GAME_OPTIONS_KEYBOARD", -15.0f},
                                              {"IDC_IN_GAME_OPTIONS_GAMEPLAY", -8.0f}};
// Display (IDD_VIDEO_OPTIONS_DIALOG): the Anti-Aliasing and Detail Level rows (y 240 .. 289) moved to Graphics; the rows
// under them (Gamma, the checks, the display line) close the gap.
constexpr int32_t kDisplayMovedRowsTop = 240, kDisplayMovedRowsEnd = 290, kDisplayRowsBelowEnd = 400;
constexpr float kDisplayRowsUp = 51.0f;  // Gamma takes Anti-Aliasing's row (297 -> 246)
// The Detail Level list's rows: kLevels4's four levels (their names and #45 t08 keys), then Custom (no retail key).
static_assert(std::size(kLevels4) == kQualityCount);
struct AdvCheck {
    const char* id;
    bool AdvancedVideoSettings::*field;
};
constexpr AdvCheck kAdvChecks[] = {
    {"IDC_SOFT_SHADOWS", &AdvancedVideoSettings::soft_shadows},
    {"IDC_HEAT_DISTORTIONS", &AdvancedVideoSettings::heat_distortion},
    {"IDC_BLOOM", &AdvancedVideoSettings::bloom},
};
constexpr const char* kGameplay = "IDD_GAMEPLAY_OPTIONS_DIALOG";
constexpr float kAdvCheckWidth = 215.0f;  // QA D8 [port]: x 33 .. 248, clear of the combo columns at x 252 and 386
constexpr const char* kPause = "IDD_GAME_OPTIONS_DIALOG";
constexpr const char* kSave = "IDD_SAVE_GAME_DIALOG";
constexpr const char* kLoad = "IDD_LOAD_GAME_DIALOG";
constexpr const char* kQuit = "IDD_DIALOG_BOX_QUIT_CONFIRM";
constexpr const char* kResConfirm = "IDD_DIALOG_BOX2_CENTERED";  // t12: wide two-button box with three centred text lines
// #1036: TEXT_SUGGEST_TUTORIAL is asked in retail's wide two-button box (retail capture: 620 units, Yes left, No right, the
// caption wrapped across it); data without it asks in kQuit.
constexpr const char* kSuggestBox = "IDD_DIALOG_BOX2";
constexpr const char* kKeyboardPages[5] = {"IDD_KEYBOARD_OPTIONS_DIALOG", "IDD_KEYBOARD_OPTIONS_DIALOG_2",
                                           "IDD_KEYBOARD_OPTIONS_DIALOG_3", "IDD_KEYBOARD_OPTIONS_DIALOG_4",
                                           "IDD_KEYBOARD_OPTIONS_DIALOG_5"};
constexpr const char* kDifficultyKeys[3] = {"TEXT_DIFFICULTY_EASY_NAME", "TEXT_DIFFICULTY_NORMAL_NAME",
                                            "TEXT_DIFFICULTY_HARD_NAME"};

bool is_port_controls(std::string_view dialog) { return ascii_iequals(dialog, kPortControlsDialog); }

int32_t keyboard_page(std::string_view dialog) {
    for (int32_t i = 0; i < 5; ++i)
        if (ascii_iequals(dialog, kKeyboardPages[i])) return i;
    return -1;
}

float to01(int32_t v) { return static_cast<float>(std::clamp(v, 0, 100)) / 100.0f; }
int32_t to100(float v) { return static_cast<int32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 100.0f)); }

// [port-text-begin: hotkey slot names (hotkeys.hpp ids), never shown]
// IDC_EDIT_* (keyboard dialogs) -> hotkey slot name (hotkeys.hpp). The order is the retail one - the edit-name
// string table (0x8063d0 .. 0x807310, stride 0x20, legacy docs/re/UI.md §4.3) lists the boxes in slot order, entry i = slot i
// (alamo_ui_hud_ui3_tests checks every entry).
struct EditSlot {
    const char* edit;
    const char* slot;
};
constexpr EditSlot kEditSlots[] = {
    {"IDC_EDIT_SELECT_ALL", "SelectAll"}, {"IDC_EDIT_SELECT_LIKE", "SelectLike"}, {"IDC_EDIT_NEXT_UNIT", "NextUnit"},
    {"IDC_EDIT_PREV_UNIT", "PreviousUnit"}, {"IDC_EDIT_GUARD", "Guard"}, {"IDC_EDIT_ATTACK", "Attack"},
    {"IDC_EDIT_STOP", "Stop"}, {"IDC_EDIT_MOVE", "Move"}, {"IDC_EDIT_WAYPOINT", "Waypoint"}, {"IDC_EDIT_RETREAT", "Retreat"},
    {"IDC_EDIT_REINFORCE", "Reinforce"}, {"IDC_EDIT_PLACE_BEACON", "PlaceBeacon"}, {"IDC_EDIT_SUPER_WEAPON", "SuperWeapon"},
    {"IDC_EDIT_ATTACK_MOVE", "AttackMove"}, {"IDC_EDIT_DEPLOY", "Ability_Deploy"}, {"IDC_EDIT_SPREAD_OUT", "Ability_SpreadOut"},
    {"IDC_EDIT_JET_PACK", "Ability_JetPack"}, {"IDC_EDIT_THERMAL_DETONATOR", "Ability_StickyBomb"},
    {"IDC_EDIT_THERMAL_DETONATOR_DROP", "Ability_UntargetedStickyBomb"}, {"IDC_EDIT_ROCKET_ATTACK", "Ability_RocketAttack"},
    {"IDC_EDIT_CABLE_ATTACK", "Ability_CableAttack"}, {"IDC_EDIT_SENSOR_PING", "Ability_FowRevealPing"},
    {"IDC_EDIT_BOOST_WEAPON_POWER", "Ability_PowerToWeapons"}, {"IDC_EDIT_SELF_DESTRUCT", "Ability_SelfDestruct"},
    {"IDC_EDIT_DEPLOY_STORMTROOPERS", "Ability_DeployTroopers"}, {"IDC_EDIT_MAXIMUM_FIREPOWER", "Ability_MaximumFirepower"},
    {"IDC_EDIT_SPRINT", "Ability_Sprint"}, {"IDC_EDIT_SYSTEM_CONTROL", "Ability_SystemControl"},
    {"IDC_EDIT_REMOTE_EXPLOSIVE", "Ability_PlaceRemoteBomb"}, {"IDC_EDIT_DETONATE_REMOTE", "Ability_DetonateRemoteBomb"},
    {"IDC_EDIT_MAGNEPULSE_SHOT", "Ability_FireLobbingSuperweapon"}, {"IDC_EDIT_LASER_DEFENSE", "Ability_LaserDefense"},
    {"IDC_EDIT_STIM_PACK", "Ability_StimPack"}, {"IDC_EDIT_SWAP_WEAPONS", "Ability_SwapWeapons"},
    {"IDC_EDIT_MINOR_LIFE_DRAIN", "Ability_MinorDrainLife"}, {"IDC_EDIT_PROXIMITY_MINES", "Ability_ProximityMines"},
    {"IDC_EDIT_DEFEND", "Ability_Defend"}, {"IDC_EDIT_TRACTOR_BEAM", "Ability_TractorBeam"},
    {"IDC_EDIT_GRAVITY_WELL", "Ability_Interdict"}, {"IDC_EDIT_BARRAGE_AREA", "Ability_Barrage"},
    {"IDC_EDIT_HUNT_ENEMIES", "Ability_Hunt"}, {"IDC_EDIT_BOOST_ENGINE_POWER", "Ability_Turbo"},
    {"IDC_EDIT_LURE_FIGHTERS", "Ability_Lure"}, {"IDC_EDIT_MISSILE_JAMMING_FIELD", "Ability_MissileShield"},
    {"IDC_EDIT_LOCK_WINGS", "Ability_SpoilerLock"}, {"IDC_EDIT_ION_CANON_SHOT", "Ability_IonCannonShot"},
    {"IDC_EDIT_DESTROY_PLANET", "Ability_DestroyPlanet"}, {"IDC_EDIT_SENSOR_JAMMING", "Ability_SensorJamming"},
    {"IDC_EDIT_STEALTH", "Ability_Stealth"}, {"IDC_EDIT_LEECH_SHIELDS", "Ability_LeechShields"},
    {"IDC_EDIT_BUZZ_DROIDS", "Ability_BuzzDroids"}, {"IDC_EDIT_SUPER_LASER", "Ability_SuperLaser"},
    {"IDC_EDIT_CLUSTER_BOMB", "Ability_ClusterBomb"}, {"IDC_EDIT_SPACE_LASER_DEFENSE", "Ability_SpaceLaserDefense"},
    {"IDC_EDIT_SPACE_SELF_DESTRUCT", "Ability_SpaceSelfDestruct"}, {"IDC_EDIT_FULL_SALVO", "Ability_FullSalvo"},
    {"IDC_EDIT_DEPLOY_SQUADRON", "DeploySquad"}, {"IDC_EDIT_DROID_ADVISOR", "DroidAdvisor"},
    {"IDC_EDIT_INITIATE_CHAT", "InitiateChat"}, {"IDC_EDIT_SCROLL_UP", "ScrollUp"}, {"IDC_EDIT_SCROLL_DOWN", "ScrollDown"},
    {"IDC_EDIT_SCROLL_LEFT", "ScrollLeft"}, {"IDC_EDIT_SCROLL_RIGHT", "ScrollRight"}, {"IDC_EDIT_CAMERA_RESET", "CameraReset"},
    {"IDC_EDIT_CAMERA_CENTER", "CameraCentre"}, {"IDC_EDIT_CAMERA_HOME", "CameraHome"},
    {"IDC_EDIT_TACTICAL_OVERVIEW", "TacticalOverview"}, {"IDC_EDIT_TETHER_CAMERA", "CameraTether"},
    {"IDC_EDIT_BATTLE_CAM", "MovieMode"}, {"IDC_EDIT_CINEMATIC_PREVIEW", "CinematicView"},
    {"IDC_EDIT_SCREEN_SHOT", "Screenshot"}, {"IDC_EDIT_QUICK_SAVE", "QuickSave"}, {"IDC_EDIT_QUICK_LOAD", "QuickLoad"},
    {"IDC_EDIT_MISSION_HOLOCRON", "MissionHolocron"}, {"IDC_EDIT_TAUNT_ONE", "Taunt1"}, {"IDC_EDIT_TAUNT_TWO", "Taunt2"},
    {"IDC_EDIT_TAUNT_THREE", "Taunt3"}, {"IDC_EDIT_GIVE_CREDITS", "GiveCredits"},
    {"IDC_EDIT_TOGGLE_INTERFACE", "ToggleInterface"}, {"IDC_EDIT_TOGGLE_PLAYER_LIST", "TogglePlayerList"},
    {"IDC_EDIT_LUCKY_SHOT", "Ability_LuckyShot"}, {"IDC_EDIT_CALL_WINGMEN", "Ability_ReplenishWingmen"},
    {"IDC_EDIT_FORCE_CRUSH", "Ability_Telekinesis"}, {"IDC_EDIT_FORCE_PUSH", "Ability_Whirlwind"},
    {"IDC_EDIT_FORCE_LIGHTNING", "Ability_Lightning"}, {"IDC_EDIT_FORCE_CORRUPT", "Ability_AreaConvert"},
    {"IDC_EDIT_FORCE_PROTECT", "Ability_TargetedInvulnerability"}, {"IDC_EDIT_CAPTURE_VEHICLE", "Ability_CaptureVehicle"},
    {"IDC_EDIT_EJECT_VEHICLE_THIEF", "Ability_EjectVehicleThief"}, {"IDC_EDIT_PROTON_BEAM", "Ability_EnergyWeapon"},
    {"IDC_EDIT_SEISMIC_CHARGE", "Ability_HarmonicBomb"}, {"IDC_EDIT_WEAKEN", "Ability_WeakenEnemy"},
    {"IDC_EDIT_INVULNERABILITY", "Ability_Invulnerability"}, {"IDC_EDIT_AOE_STUN", "Ability_AreaStun"},
    {"IDC_EDIT_COMMAND_TURRET", "Ability_TargetedHack"}, {"IDC_EDIT_REPAIR_VEHICLE", "Ability_TargetedRepair"},
    {"IDC_EDIT_FLAME_THROWER", "Ability_FlameThrower"}, {"IDC_EDIT_REDIRECT_FIREPOWER", "Ability_HomeOne"},
    {"IDC_EDIT_LIGHTSABER_THROW", "Ability_SaberThrow"}, {"IDC_EDIT_HERO_CLOAK", "Ability_ForceCloak"},
    {"IDC_EDIT_FORCE_CONFUSE", "Ability_ForceConfuse"}, {"IDC_EDIT_FORCE_SIGHT", "Ability_ForceSight"},
    {"IDC_EDIT_BERSERKER", "Ability_Berserker"}, {"IDC_EDIT_CONTAMINATE", "Ability_RadioactiveContaminate"},
    {"IDC_EDIT_INFECTION", "Ability_Infection"}, {"IDC_EDIT_DRAIN_LIFE", "Ability_DrainLife"},
    {"IDC_EDIT_SUMMON_RANCOR", "Ability_Summon"}, {"IDC_EDIT_BLAST", "Ability_Blast"},
    {"IDC_EDIT_SHIELD_FLARE", "Ability_ShieldFlare"}, {"IDC_EDIT_SONIC_STUN", "Ability_Stun"},
    {"IDC_EDIT_BRIBE", "Ability_TacticalBribe"}, {"IDC_EDIT_ASSAULT", "Ability_FoCFullSalvo"},
    {"IDC_EDIT_SENSOR_JAM", "Ability_FoCSensorJamming"},
    // [port: Gabriel] IDD_PORT_CAMERA_CONTROLS_DIALOG
    {"IDC_EDIT_PORT_PAUSE", "Pause"}, {"IDC_EDIT_PORT_YAW_LEFT", "CameraYawLeft"}, {"IDC_EDIT_PORT_YAW_RIGHT", "CameraYawRight"},
    {"IDC_EDIT_PORT_PITCH_UP", "CameraPitchUp"}, {"IDC_EDIT_PORT_PITCH_DOWN", "CameraPitchDown"},
    {"IDC_EDIT_PORT_ROLL_LEFT", "CameraRollLeft"}, {"IDC_EDIT_PORT_ROLL_RIGHT", "CameraRollRight"},
    {"IDC_EDIT_PORT_SCROLL_UP", "ScrollUp"}, {"IDC_EDIT_PORT_SCROLL_DOWN", "ScrollDown"}, {"IDC_EDIT_PORT_SCROLL_LEFT", "ScrollLeft"},
    {"IDC_EDIT_PORT_SCROLL_RIGHT", "ScrollRight"}, {"IDC_EDIT_PORT_ZOOM_IN", "CameraZoomIn"},
    {"IDC_EDIT_PORT_ZOOM_OUT", "CameraZoomOut"},   {"IDC_EDIT_PORT_GALACTIC_ZOOM_IN", "GalacticMapZoomIn"},
    {"IDC_EDIT_PORT_GALACTIC_ZOOM_OUT", "GalacticMapZoomOut"},
    {"IDC_EDIT_PORT_LEVEL_HORIZON", "CameraLevelHorizon"},
    {"IDC_EDIT_PORT_FOCUS_SELECTION", "CameraFocusSelection"},
    {"IDC_EDIT_PORT_FIGHTER_WING", "SelectFighterWing"},
    {"IDC_EDIT_PORT_BOMBER_WING", "SelectBomberWing"},
    {"IDC_EDIT_PORT_FLEET_CREATE", "FleetGroupCreate"},
    {"IDC_EDIT_PORT_FLEET_UNGROUP", "FleetGroupUngroup"},
    {"IDC_EDIT_PORT_FLEET_LOCK", "FleetGroupLock"},
    {"IDC_EDIT_PORT_FLEET_COHESION", "FleetCohesion"},
};
// [port-text-end]

MenuAction act(MenuAction::Kind k) {
    MenuAction a;
    a.kind = k;
    return a;
}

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

namespace {
// The queue modifier list (docs/DECISIONS.md "Camera and controls"): the stored modifier bits and the row's name, retail's
// key names TEXT_KEY_SHIFT / CONTROL / ALT (#45 t08); the table has no "None" [port].
struct QueueModChoice {
    uint8_t mods;
    const char* key;
    const char32_t* english;
};
// [port-text-begin: the keys' stand-ins, and None]
constexpr QueueModChoice kQueueModChoices[] = {
    {kModShift, "TEXT_KEY_SHIFT", U"Shift"}, {kModCtrl, "TEXT_KEY_CONTROL", U"Ctrl"}, {kModAlt, "TEXT_KEY_ALT", U"Alt"}, {0, nullptr, U"None"}};
// [port-text-end]
std::u32string fov_text(float deg) { return ascii32(std::to_string(static_cast<int>(std::lround(deg)))); }
std::u32string value_text(int32_t v) { return ascii32(std::to_string(v)); }
std::u32string fps_text(const GuiManager& gui, int32_t v) { return gui.port_text(ascii32(std::to_string(v) + " fps")); }
// QA D8 [port]: the combos the port adds hold plain ASCII choices, so they read in the dialog's caption font. The shipped
// combos keep the skin's Combo_Box font (GUIDialogs.xml: Arial Unicode MS, for translated text).
void use_ui_font(GuiDialog& d, std::initializer_list<const char*> ids) {
    for (const char* id : ids)
        if (GuiControl* c = d.get(id)) c->ui_font = true;
}
// [port: Gabriel] hides a shipped slider and the end captions beside it (Low / Off / Max / High: statics with no id of their
// own, found by their row and by sitting clear of the row's title on the left, which ends well before the slider's start).
void hide_slider(GuiDialog& d, const char* id) {
    const GuiControl* s = d.get(id);
    if (!s || !s->def) return;
    const int32_t x = s->def->x, y = s->def->y;
    d.show(id, false);
    for (size_t i = 0; i < d.size(); ++i) {
        GuiControl& c = d[i];
        if (c.type == GuiGadgetType::Text && c.def && c.def->x >= x - 70 && std::abs(c.def->y - y) <= 4) c.visible = false;
    }
}
// The items of a list of named levels, in the dialog's text path (pseudo-localization, translation).
std::vector<std::u32string> level_items(const GuiManager& gui, std::span<const LevelChoice> choices) {
    std::vector<std::u32string> items;
    for (const LevelChoice& c : choices) items.push_back(text_or_port(gui.text_db(), c.key, c.label));
    return items;
}
// [port: Gabriel 2026-11-13] The Upscaler Quality list's rows for an upscaler: each level's name and that upscaler's ratio
// ("Quality (1.5x)" for FSR, "Quality (1.7x)" for XeSS); the bare names while the upscaler is Off.
std::vector<std::u32string> upscale_quality_items(const GuiManager& gui, int32_t upscaler) {
    std::vector<std::u32string> items = level_items(gui, kUpscaleQualityChoices);
    if (upscaler != kUpscalerFsr && upscaler != kUpscalerXess) return items;
    const auto& ratios = kUpscaleRatioLabels[upscaler == kUpscalerFsr ? 0 : 1];
    for (size_t i = 0; i < items.size() && i < std::size(ratios); ++i) items[i] += U" (" + std::u32string(ratios[i]) + U")";
    return items;
}
// [port: Gabriel 2026-11-13] Graphics: an upscaler (FSR or XeSS) is its own anti-aliasing and picks its own render size, so
// while the Upscaler list names one the Anti-aliasing and Render Scale lists are greyed out (their choices are kept); while it
// says Off the Upscaler Quality list is. The Quality rows show the picked upscaler's ratios.
void enable_upscale_rows(const GuiManager& gui, GuiDialog& d) {
    const GuiControl* up = d.get("IDC_PORT_UPSCALER");
    const int32_t type = up && up->selected >= 0 && static_cast<size_t>(up->selected) < std::size(kUpscalerChoices)
                             ? kUpscalerChoices[static_cast<size_t>(up->selected)].value
                             : kUpscalerOff;
    const bool on = type != kUpscalerOff;
    for (const char* id : {"IDC_PORT_ANTI_ALIASING", "IDC_PORT_ANTI_ALIASING_TEXT", "IDC_PORT_RENDER_SCALE", "IDC_PORT_RENDER_SCALE_TEXT"})
        d.enable(id, !on);
    for (const char* id : {"IDC_PORT_UPSCALE_QUALITY", "IDC_PORT_UPSCALE_QUALITY_TEXT"}) d.enable(id, on);
    if (const GuiControl* q = d.get("IDC_PORT_UPSCALE_QUALITY")) d.set_items("IDC_PORT_UPSCALE_QUALITY", upscale_quality_items(gui, type), q->selected);
}
// The advanced options the player is on now: the host's, else (a host with no advanced provider) the Detail value for all seven.
AdvancedVideoSettings current_advanced(const MenuProviders& p, const VideoSettings& v) {
    if (p.advanced_video) return p.advanced_video();
    AdvancedVideoSettings a;
    set_advanced_detail(a, v.detail);
    return a;
}
// The row a list has selected, when it names one of `count` choices.
std::optional<size_t> picked(const GuiDialog& d, const char* id, size_t count) {
    const GuiControl* c = d.get(id);
    if (!c || c->selected < 0 || static_cast<size_t>(c->selected) >= count) return std::nullopt;
    return static_cast<size_t>(c->selected);
}
// The row of a percent list a stored value shows: the largest choice not above it (a value between rows shows the row below).
size_t percent_row(std::span<const int32_t> choices, int32_t pct) {
    size_t row = 0;
    for (size_t i = 0; i < choices.size(); ++i)
        if (choices[i] <= pct) row = i;
    return row;
}
size_t ui_scale_row(int32_t pct) { return percent_row(kUiScaleChoices, pct); }  // IDC_PORT_UI_SCALE
// The rows of a percent list ("100 %", ...).
std::vector<std::u32string> percent_items(const GuiManager& gui, std::span<const int32_t> choices) {
    std::vector<std::u32string> items;
    for (const int32_t pct : choices) items.push_back(gui.port_text(ascii32(std::to_string(pct) + " %")));
    return items;
}
}  // namespace

void FrontEnd::fill_port_controls(GuiDialog& d, const CameraSettings& s) {
    d.set_items("IDC_PORT_CAMERA_MODE",
                {gui_->port_text(U"Current Controls"), gui_->port_text(U"Tactical 360"), gui_->port_text(U"Classic Retail")},
                static_cast<int32_t>(s.tactical_camera_mode));  // the row = the enum value (#1185)
    d.set_checked("IDC_PORT_CHORD_ORBIT", s.chord_orbit);
    d.enable("IDC_PORT_CHORD_ORBIT", s.tactical_camera_mode == TacticalCameraMode::Tactical360);
    d.set_range("IDC_PORT_GALACTIC_FOV_SLIDER", static_cast<int32_t>(kGalacticFovMinDeg), static_cast<int32_t>(kGalacticFovMaxDeg));
    d.set_range("IDC_PORT_TACTICAL_FOV_SLIDER", static_cast<int32_t>(kTacticalFovMinDeg), static_cast<int32_t>(kTacticalFovMaxDeg));
    d.set_value("IDC_PORT_GALACTIC_FOV_SLIDER", static_cast<int32_t>(std::lround(s.galactic_fov_deg)));
    d.set_value("IDC_PORT_TACTICAL_FOV_SLIDER", static_cast<int32_t>(std::lround(s.tactical_fov_deg)));
    d.set_text("IDC_PORT_GALACTIC_FOV_VALUE", fov_text(s.galactic_fov_deg));
    d.set_text("IDC_PORT_TACTICAL_FOV_VALUE", fov_text(s.tactical_fov_deg));
    std::vector<std::u32string> mods;
    int32_t sel = 0;
    for (const QueueModChoice& q : kQueueModChoices) {
        if (q.mods == s.queue_mods) sel = static_cast<int32_t>(mods.size());
        mods.push_back(text_or_port(gui_->text_db(), q.key, q.english));
    }
    d.set_items("IDC_PORT_QUEUE_MODIFIER", std::move(mods), sel);
    use_ui_font(d, {"IDC_PORT_CAMERA_MODE", "IDC_PORT_QUEUE_MODIFIER"});
    d.set_checked("IDC_PORT_SHOW_PATH_LINES", s.show_path_lines);
    d.set_checked("IDC_PORT_FLEET_GROUPS", s.fleet_groups);
    fill_keyboard(d);
}

CameraSettings FrontEnd::read_port_controls(const GuiDialog& d) const {
    CameraSettings s = p_.camera_settings ? p_.camera_settings() : CameraSettings{};
    if (const GuiControl* c = d.get("IDC_PORT_CAMERA_MODE"))
        s.tactical_camera_mode = c->selected == 1   ? TacticalCameraMode::Tactical360
                                 : c->selected == 2 ? TacticalCameraMode::ClassicRetail
                                                    : TacticalCameraMode::CurrentControls;
    if (const GuiControl* c = d.get("IDC_PORT_CHORD_ORBIT")) s.chord_orbit = c->checked;
    if (const GuiControl* c = d.get("IDC_PORT_GALACTIC_FOV_SLIDER")) s.galactic_fov_deg = static_cast<float>(c->value);
    if (const GuiControl* c = d.get("IDC_PORT_TACTICAL_FOV_SLIDER")) s.tactical_fov_deg = static_cast<float>(c->value);
    if (const GuiControl* c = d.get("IDC_PORT_QUEUE_MODIFIER"); c && c->selected >= 0 && static_cast<size_t>(c->selected) < std::size(kQueueModChoices))
        s.queue_mods = kQueueModChoices[c->selected].mods;
    if (const GuiControl* c = d.get("IDC_PORT_SHOW_PATH_LINES")) s.show_path_lines = c->checked;
    if (const GuiControl* c = d.get("IDC_PORT_FLEET_GROUPS")) s.fleet_groups = c->checked;
    return s;
}

int32_t keyboard_edit_slot(std::string_view control_id) {
    if (ascii_istarts_with(control_id, "IDC_EDIT_GROUP_") && control_id.size() == std::string_view("IDC_EDIT_GROUP_0_SELECT").size()) {
        const char d = control_id[15];
        if (d >= '0' && d <= '9') return d == '0' ? 9 : d - '1';  // slot 0..8 = groups 1..9, slot 9 = group 0
    }
    for (const EditSlot& e : kEditSlots)
        if (ascii_iequals(control_id, e.edit)) return hotkey_slot(e.slot);
    return -1;
}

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
        const std::string set = trimmed(c->campaign_set).empty() ? c->name : trimmed(c->campaign_set);
        const std::string_view cs = c->raw_value("Supports_Custom_Settings");
        const bool custom = ascii_iequals(trimmed(cs), "true") || ascii_iequals(trimmed(cs), "yes") || trimmed(cs) == "1";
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
    if (!t.empty()) gui_->close(t);
    push(dialog);
}

void FrontEnd::pop() {
    const std::string t = top();
    if (!t.empty()) gui_->close(t);
}

void FrontEnd::show_main_menu() {
    in_game_ = false;
    gui_->close_all();
    gui_->set_backdrop("MenuBack_overlay.tga");  // [port] the front end's 2D backdrop
    push(kMain);
}

void FrontEnd::show_pause_menu() {
    in_game_ = true;
    gui_->set_backdrop({});
    if (!gui_->find(kPause)) push(kPause);
}

void FrontEnd::close_pause_menu() {
    // Everything opened from the pause menu sits above it; #1095: its quit question replaces it.
    if (quit_action_ == "main" && gui_->find(kQuit)) {
        gui_->close(kQuit);
        quit_action_.clear();
    }
    while (gui_->find(kPause)) pop();
}

// #1095: the quit question asked from the menu stands in for it (the menu is hidden, the game stays paused).
bool FrontEnd::pause_menu_open() const {
    return gui_ && (gui_->find(kPause) != nullptr || (quit_action_ == "main" && gui_->find(kQuit) != nullptr));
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

// #452 (0xe9920 [H]): New Campaign. The first click (the profile's TutorialsPlayed empty) has the host write "-1" and asks
// TEXT_SUGGEST_TUTORIAL; later ones open the dialog.
void FrontEnd::new_campaign(std::vector<MenuAction>& out) {
    if (!main_campaign()) {
        go(kCampaignSelect);
        return;
    }
    if (tutorial_asked_ || !p_.tutorials_played || !p_.tutorials_played().empty()) {
        go(kMainCampaign);
        return;
    }
    tutorial_asked_ = true;  // asked once, also before the host's profile says so
    out.push_back(act(MenuAction::Kind::TutorialSuggested));
    quit_action_ = "suggest_tutorial";
    push(gui_->has_dialog(kSuggestBox) ? kSuggestBox : kQuit);
}

int32_t FrontEnd::difficulty_of(const GuiDialog& d) const {
    if (const GuiControl* s = d.get("IDC_CAMPAIGN_DIFFICULTY_SLIDER")) return s->value;
    for (int32_t i = 0; i < 3; ++i) {
        static constexpr const char* kRadios[3][2] = {{"IDC_RADIO_CUSTOM_EASY", "IDC_RADIO_EASY"},
                                                      {"IDC_RADIO_CUSTOM_MEDIUM", "IDC_RADIO_MEDIUM"},
                                                      {"IDC_RADIO_CUSTOM_HARD", "IDC_RADIO_HARD"}};
        for (const char* r : kRadios[i])
            if (const GuiControl* c = d.get(r); c && c->checked) return i;
    }
    return 1;
}

void FrontEnd::fill_campaign_select(GuiDialog& d) {
    std::vector<std::u32string> items;
    for (const CampaignSetInfo& s : menu_.story) items.push_back(text(s.text_id.empty() ? s.set : s.text_id));
    const int32_t sel = d.get("IDC_CAMPAIGNS_LIST") ? d.get("IDC_CAMPAIGNS_LIST")->selected : -1;
    d.set_items("IDC_CAMPAIGNS_LIST", std::move(items), sel >= 0 ? sel : (menu_.story.empty() ? -1 : 0));
    d.set_range("IDC_CAMPAIGN_DIFFICULTY_SLIDER", 0, 2);
    const int32_t diff = difficulty_of(d);
    d.set_text("IDC_STATIC_DIFFICULTY_NAME", text(kDifficultyKeys[std::clamp(diff, 0, 2)]));
    const GuiControl* list = d.get("IDC_CAMPAIGNS_LIST");
    const CampaignSetInfo* s = list && list->selected >= 0 && static_cast<size_t>(list->selected) < menu_.story.size()
                                   ? &menu_.story[static_cast<size_t>(list->selected)]
                                   : nullptr;
    const char* buttons[2] = {"IDC_PLAY_FACTION_A_BUTTON", "IDC_PLAY_FACTION_B_BUTTON"};
    for (size_t b = 0; b < 2; ++b) {
        const bool has = s && b < s->factions.size();
        d.show(buttons[b], has);
        if (has) d.set_text(buttons[b], faction_label(s->factions[b].faction));
    }
    // IDC_STATIC_DIFFICULTY_DESCRIPTION (one line, 200 x 16 units) keeps its empty .rc caption: retail's code never
    // names it (nor this dialog), so no campaign description is written into it.
}

void FrontEnd::fill_custom_staging(GuiDialog& d) {
    std::vector<std::u32string> items;
    for (const CampaignSetInfo& s : menu_.custom) items.push_back(text(s.text_id.empty() ? s.set : s.text_id));
    const GuiControl* l0 = d.get("IDC_STAGING_MAP_LIST");
    const int32_t sel = l0 && l0->selected >= 0 ? l0->selected : (menu_.custom.empty() ? -1 : 0);
    d.set_items("IDC_STAGING_MAP_LIST", std::move(items), sel);
    const CampaignSetInfo* s = sel >= 0 && static_cast<size_t>(sel) < menu_.custom.size() ? &menu_.custom[static_cast<size_t>(sel)]
                                                                                        : nullptr;
    std::vector<std::u32string> factions;
    if (s)
        for (const CampaignChoice& c : s->factions) factions.push_back(faction_label(c.faction));
    const GuiControl* fc = d.get("IDC_FACTION_COMBO");
    const int32_t fsel = fc && fc->selected >= 0 && static_cast<size_t>(fc->selected) < factions.size() ? fc->selected : 0;
    d.set_items("IDC_FACTION_COMBO", std::move(factions), fsel);
    d.set_text("IDC_CAMPAIGN_DESCRIPTION", s ? text(s->description_text) : std::u32string());
    // #1032 (retail capture retail-1032-gc-setup-dialog.jpg [M]): Custom Maps shows under Official Maps, greyed out when
    // there are no custom maps. [port] The port lists no user-made galactic maps, so it is always greyed out.
    d.show("IDC_SELECT_OFFICIAL_MAPS", true);
    d.show("IDC_SELECT_CUSTOM_MAPS", true);
    d.enable("IDC_SELECT_CUSTOM_MAPS", false);
    // #1032 (0xfacb0 / 0x102c50 [H]): the map picture, the galaxy with the selected campaign's planets as grey dots.
    d.set_image("IDC_IMAGE", std::string(kGalacticMapImage));
    if (GuiControl* img = d.get("IDC_IMAGE")) {
        img->markers.clear();
        if (s)
            for (const Vec2f& p : s->map_dots) img->markers.push_back({p, {}, kGalacticMapDotColor, std::string(kGalacticMapDot)});
    }
}

// IDD_SELECT_TUTORIAL_DIALOG (0xe4c70 [H], after the opener fills the list and on every selection): the selected
// campaign's Description_Text in IDC_CAMPAIGN_DESCRIPTION (Thrawn's Revenge: "Click 'Start Game' below ...").
void FrontEnd::fill_tutorial_description(GuiDialog& d) {
    const GuiControl* list = d.get("IDC_STAGING_MAP_LIST");
    const CampaignSetInfo* s = list && list->selected >= 0 && static_cast<size_t>(list->selected) < menu_.tutorials.size()
                                   ? &menu_.tutorials[static_cast<size_t>(list->selected)]
                                   : nullptr;
    d.set_text("IDC_CAMPAIGN_DESCRIPTION", s && !s->description_text.empty() ? text(s->description_text) : std::u32string());
}

std::u32string FrontEnd::skirmish_row_text(const SkirmishMapInfo& m) const {
    if (!m.label.empty()) return m.label;
    if (m.name_key.empty()) return ascii32(map_file_label(m.map));
    // "(%d) %s": the player count and the localised name; the raw key when the text database has no entry (legacy docs/re/UI.md 9.3).
    std::u32string t = gui_->text_db() && gui_->text_db()->find(m.name_key) ? gui_->caption_text(m.name_key) : utf8_to_utf32(m.name_key);
    return ascii32("(" + std::to_string(m.players ? m.players : m.max_players) + ") ") + t;
}

// The rows of the active tab and game type (legacy docs/re/UI.md 9.4: a space map is listed under Space, the others under Land; ccpgt t02:
// Capture Control Points lists the land maps with the CONTROL tag), each by row text case-insensitively, ties by map id. The selection is the map selected last for that game type when it is listed
// (legacy docs/re/UI.md 9.5 / 9.7), else row 0 (as retail's 0xfb950; no map is preferred by name). The row selected becomes the
// map remembered for the type.
void FrontEnd::fill_skirmish_maps(GuiDialog& d) {
    struct Row {
        size_t index;
        std::u32string text;
    };
    std::vector<Row> rows;
    const auto listed = [this](const SkirmishMapInfo& m) {
        if (m.custom != custom_tab_) return false;
        if (game_type_ == kSkirmishGameSpace) return m.space;
        return !m.space && (game_type_ != kSkirmishGameControl || m.control);
    };
    for (size_t i = 0; i < maps_.size(); ++i)
        if (listed(maps_[i])) rows.push_back({i, skirmish_row_text(maps_[i])});
    std::sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
        const SkirmishMapInfo &ma = maps_[a.index], &mb = maps_[b.index];
        if (a.text != b.text) {
            const bool ab = row_text_less(a.text, b.text), ba = row_text_less(b.text, a.text);
            if (ab != ba) return ab;
        }
        if (ma.map != mb.map) return ma.map < mb.map;
        return a.index < b.index;
    });
    map_view_.clear();
    std::vector<std::u32string> items;
    int32_t sel = rows.empty() ? -1 : 0;
    int32_t last = -1;
    const size_t slot = game_type_ == kSkirmishGameSpace ? 1 : 0;
    const std::string& last_map = last_map_[slot];
    for (size_t r = 0; r < rows.size(); ++r) {
        const SkirmishMapInfo& m = maps_[rows[r].index];
        map_view_.push_back(rows[r].index);
        items.push_back(std::move(rows[r].text));
        if (last < 0 && !last_map.empty() && ascii_iequals(m.map, last_map)) last = static_cast<int32_t>(r);
    }
    if (last >= 0) sel = last;
    d.set_items("IDC_STAGING_MAP_LIST", std::move(items), sel);
    if (sel >= 0) last_map_[slot] = maps_[map_view_[static_cast<size_t>(sel)]].map;
    fill_skirmish_preview(d);
}

int32_t FrontEnd::skirmish_map_row(std::string_view map) const {
    for (size_t r = 0; r < map_view_.size(); ++r)
        if (ascii_iequals(maps_[map_view_[r]].map, map)) return static_cast<int32_t>(r);
    return -1;
}

void FrontEnd::fill_skirmish_game_types(GuiDialog& d) {
    // legacy docs/re/UI.md 9.7: game types 2 Land, 3 Space and 4 Capture Control Points, each named by the text database's game
    // type entry. The rows stay in that order whatever their text (#1117: retail lists Land, Space, Land Control): the rc
    // marks the list LBS_SORT, but the list gadget keeps rows in insertion order (UI.md 3.7.1 [M]; the LBS_SORT GC map list
    // is unsorted in retail too). The row of the type selected last is selected.
    struct Row {
        int32_t type;
        std::u32string text;
    };
    std::vector<Row> rows{{kSkirmishGameLand, text_or("TEXT_GAME_TYPE_TEAM_LAND", gui_->port_text(U"Land"))},
                          {kSkirmishGameSpace, text_or("TEXT_GAME_TYPE_TEAM_SPACE", gui_->port_text(U"Space"))},
                          {kSkirmishGameControl, text_or("TEXT_GAME_TYPE_CAPTURE_CONTROL_POINTS", gui_->port_text(U"Capture Control Points"))}};
    game_type_rows_.clear();
    std::vector<std::u32string> items;
    for (Row& r : rows) {
        game_type_rows_.push_back(r.type);
        items.push_back(std::move(r.text));
    }
    d.set_items("IDC_GAME_TYPE_LIST", std::move(items), skirmish_game_type_row(game_type_));
}

int32_t FrontEnd::skirmish_game_type_row(int32_t type) const {
    for (size_t r = 0; r < game_type_rows_.size(); ++r)
        if (game_type_rows_[r] == type) return static_cast<int32_t>(r);
    return -1;
}

void FrontEnd::fill_skirmish_colours(GuiDialog& d) {
    char id[32];
    for (int32_t p = 0; p < skirmish_slots_; ++p) {  // the shown slots
        std::snprintf(id, sizeof id, "IDC_PLAYER_COLOR_%d", p);
        const bool has = !colour_palette_.empty();
        d.show(id, has);
        if (!has) continue;
        // legacy docs/re/UI.md 3.7.1: one U+25A0 per palette entry, drawn in the entry's colour.
        d.set_items(id, std::vector<std::u32string>(colour_palette_.size(), std::u32string(1, 0x25A0)),
                    skirmish_slot_open(d, p) ? -1 : std::min(slot_colour_[p], static_cast<int32_t>(colour_palette_.size()) - 1));
        if (GuiControl* c = d.get(id)) c->item_colors = colour_palette_;
    }
}

int32_t FrontEnd::skirmish_colour(int32_t slot) const {
    return slot >= 0 && slot < skirmish_slots_ && !colour_palette_.empty() ? std::min(slot_colour_[slot], static_cast<int32_t>(colour_palette_.size()) - 1) : -1;
}

// IDC_IMAGE and its start numbers for the selected row (legacy docs/re/UI.md 9.6 / 9.6.1); IDC_SCENARIO_DESCRIPTION_TEXT_BOX is switched
// off and never filled (9.6.2).
void FrontEnd::fill_skirmish_preview(GuiDialog& d) {
    const GuiControl* list = d.get("IDC_STAGING_MAP_LIST");
    const SkirmishMapInfo* m = list && list->selected >= 0 && static_cast<size_t>(list->selected) < map_view_.size()
                                   ? &maps_[map_view_[static_cast<size_t>(list->selected)]]
                                   : nullptr;
    SkirmishPreview pv;
    if (m && p_.skirmish_preview) pv = p_.skirmish_preview(*m);
    d.set_image("IDC_IMAGE", pv.texture);
    if (GuiControl* c = d.get("IDC_IMAGE")) {
        c->markers.clear();
        for (size_t i = 0; i < pv.starts.size(); ++i)  // start i shows the number i + 1, opaque white
            c->markers.push_back({pv.starts[i], ascii32(std::to_string(i + 1)), Rgba8{255, 255, 255, 255}});
    }
    d.set_text("IDC_SCENARIO_DESCRIPTION_TEXT_BOX", std::u32string());
    d.show("IDC_SCENARIO_DESCRIPTION_TEXT_BOX", false);
}

// legacy docs/re/UI.md 9.7: the picks are stored as they are, then in slot order slot 0 keeps its colour and each later slot whose colour
// an earlier slot uses takes the lowest colour index no earlier slot uses; the combos show the result.
void FrontEnd::resolve_skirmish_colours(GuiDialog& d) {
    const int32_t kUsed = skirmish_slots_;  // every shown slot
    const auto palette = static_cast<int32_t>(colour_palette_.size());
    for (int32_t p = 1; p < kUsed; ++p) {
        if (skirmish_slot_open(d, p)) continue;  // no player: not in the rule, shown blank
        const auto taken = [&](int32_t col) {
            for (int32_t q = 0; q < p; ++q)
                if (!skirmish_slot_open(d, q) && slot_colour_[q] == col) return true;
            return false;
        };
        if (!taken(slot_colour_[p])) continue;
        for (int32_t col = 0; col < palette; ++col)
            if (!taken(col)) {
                slot_colour_[p] = col;
                break;
            }
    }
    char id[32];
    for (int32_t p = 0; p < kUsed; ++p) {
        std::snprintf(id, sizeof id, "IDC_PLAYER_COLOR_%d", p);
        const GuiControl* c = d.get(id);
        const int32_t want = skirmish_slot_open(d, p) ? -1 : slot_colour_[p];
        if (c && c->selected != want) d.set_selected(id, want);
    }
}

// ---- advanced game options ----
TechSliderRange tech_slider_range(const CampaignChoice& c, int32_t adjustment) {
    TechSliderRange r;
    r.adjustment = adjustment;
    r.lo = c.min_custom_tech - adjustment;
    r.hi = std::max(r.lo, c.max_custom_tech - adjustment);
    return r;
}

namespace {
constexpr int32_t kCreditStep = 1000;  // [port]
constexpr const char* kAutoKeys[4] = {"TEXT_ALLOW_AUTORESOLVE_ALWAYS", "TEXT_ALLOW_AUTORESOLVE_NEVER", "TEXT_ALLOW_AUTORESOLVE_ASK",
                                      "TEXT_ALLOW_AUTORESOLVE_OVERWHELMING_ODDS"};
}  // namespace

void FrontEnd::fill_game_options(GuiDialog& d, const GameOptionsSetup& o) {
    const int32_t lo = std::max(0, o.min_credits / kCreditStep), hi = std::max(lo, o.max_credits / kCreditStep);
    d.set_range("IDC_SKIRMISH_CREDITS_SLIDER", lo, hi);
    d.set_value("IDC_SKIRMISH_CREDITS_SLIDER", std::clamp(o.credits / kCreditStep, lo, hi));
    // the campaign's custom tech bounds shifted by the faction's adjustment (tech_range_).
    const int32_t tlo = tech_range_.lo, thi = tech_range_.hi;
    d.set_range("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER", tlo, thi);
    d.set_value("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER", std::clamp(o.start_tech, tlo, thi));
    d.set_range("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER", tlo, thi);
    d.set_value("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER", std::clamp(o.max_tech, tlo, thi));
    // CBS_SORT is not acted on by the gadget (legacy docs/re/UI.md 3.7.1 [M]): the rows stay in option order 0..3.
    std::vector<std::u32string> rows;
    for (const char* k : kAutoKeys) rows.push_back(text(k));
    d.set_items("IDC_ALLOW_AUTORESOLVE_COMBO", std::move(rows), std::clamp(o.auto_resolve, 0, 3));
    // mcx8 t10 (AI_GALACTIC_TOKENS §4 [M]): FoC clears random events (flag 0x10) when the dialog opens and greys the box;
    // no handler sets it.
    (void)o.random_events;
    d.set_checked("IDC_ALLOW_RANDOM_EVENTS", false);
    d.enable("IDC_ALLOW_RANDOM_EVENTS", false);
    show_game_option_values(d);
}

GameOptionsSetup FrontEnd::read_game_options(const GuiDialog& d) const {
    GameOptionsSetup o = p_.game_option_defaults;
    if (const GuiControl* c = d.get("IDC_SKIRMISH_CREDITS_SLIDER")) o.credits = c->value * kCreditStep;
    const int32_t tlo = tech_range_.lo, thi = tech_range_.hi;  // mcx4 t19
    if (const GuiControl* c = d.get("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER")) o.start_tech = std::clamp(c->value, tlo, thi);
    if (const GuiControl* c = d.get("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER")) o.max_tech = std::clamp(c->value, tlo, thi);
    o.max_tech = std::max(o.max_tech, o.start_tech);
    if (const GuiControl* c = d.get("IDC_ALLOW_AUTORESOLVE_COMBO"); c && c->selected >= 0) o.auto_resolve = std::clamp(c->selected, 0, 3);
    o.random_events = false;  // flag 0x10 is never set in FoC
    o.set = options_changed_;  // flag 0x20, not "accepted"
    return o;
}

// ---- the skirmish options dialog ----
namespace {
const char* win_condition_key(int32_t w) {
    switch (w) {
        case kWinAllUnits: return "TEXT_WIN_CONDITION_ALL_ENEMY_UNITS_DESTROYED";
        case kWinAllStructures: return "TEXT_WIN_CONDITION_ALL_ENEMY_STRUCTURES_DESTROYED";
        case kWinCommandHq: return "TEXT_WIN_CONDITION_ENEMY_COMMAND_HQ_DESTROYED";
        case kWinControlPoints: return "TEXT_WIN_CONDITION_CONTROL_POINT_DOMINATION";
        default: return "TEXT_WIN_CONDITION_SPACE_ENEMY_STARBASE_DESTROYED";
    }
}
}  // namespace

void FrontEnd::fill_skirmish_options(GuiDialog& d, const SkirmishOptionsSetup& o) {
    const int32_t lo = std::max(0, o.min_credits / kCreditStep), hi = std::max(lo, o.max_credits / kCreditStep);
    d.set_range("IDC_SKIRMISH_CREDITS_SLIDER", lo, hi);
    d.set_value("IDC_SKIRMISH_CREDITS_SLIDER", std::clamp(o.credits / kCreditStep, lo, hi));
    d.set_checked("IDC_ALLOW_HEROES", o.heroes);
    d.set_checked("IDC_ALLOW_STARTING_UNIT_PURCHASE", o.starting_units);
    d.set_checked("IDC_ALLOW_SUPER_WEAPONS", o.super_weapons);
    d.set_checked("IDC_PRE_BUILT_BASE", o.prebuilt_base);
    // legacy docs/re/UI.md 9.7 (0x4ace40): the rows of the game type; the value steps to the type's default when it is not one of them
    // (0x4ad000). CBS_SORT is not acted on by the gadget (legacy docs/re/UI.md 3.7.1 [M]): the rows stay in condition order.
    skirmish_win_rows_ = game_type_ == kSkirmishGameControl ? std::vector<int32_t>{kWinControlPoints}
                         : game_type_ == kSkirmishGameSpace ? std::vector<int32_t>{kWinAllUnits, kWinStarbase}
                                                            : std::vector<int32_t>{kWinAllUnits, kWinAllStructures, kWinCommandHq};
    // mcx4 t14 (0x4acf00 / 0x4ad000): the type's default is MP_Default_Land / Space_Tactical_Win_Condition; one the rows
    // lack steps to the next row above it, wrapping to the first [M: step order].
    const int32_t fallback = game_type_ == kSkirmishGameControl ? kWinControlPoints : game_type_ == kSkirmishGameSpace ? o.space_default_win : o.land_default_win;
    int32_t sel = -1;
    for (size_t i = 0; i < skirmish_win_rows_.size(); ++i)
        if (skirmish_win_rows_[i] == o.win_condition) sel = static_cast<int32_t>(i);
    for (size_t i = 0; i < skirmish_win_rows_.size() && sel < 0; ++i)
        if (skirmish_win_rows_[i] == fallback) sel = static_cast<int32_t>(i);
    for (size_t i = 0; i < skirmish_win_rows_.size() && sel < 0; ++i)
        if (skirmish_win_rows_[i] > fallback) sel = static_cast<int32_t>(i);
    if (sel < 0 && !skirmish_win_rows_.empty()) sel = 0;
    std::vector<std::u32string> rows;
    for (const int32_t w : skirmish_win_rows_) rows.push_back(text(win_condition_key(w)));
    d.set_items("IDC_WIN_CONDITION_COMBO", std::move(rows), sel);
    skirmish_options_rules(d);
}

void FrontEnd::skirmish_options_rules(GuiDialog& d) const {
    if (const GuiControl* c = d.get("IDC_SKIRMISH_CREDITS_SLIDER")) d.set_text("IDC_SKIRMISH_CREDITS_VALUE", ascii32(std::to_string(c->value * kCreditStep)));
    // 0x4aceb0: the HQ condition forces the pre-built base on and disables the box; the Space type unchecks and disables it.
    const GuiControl* w = d.get("IDC_WIN_CONDITION_COMBO");
    const int32_t win = w && w->selected >= 0 && static_cast<size_t>(w->selected) < skirmish_win_rows_.size()
                            ? skirmish_win_rows_[static_cast<size_t>(w->selected)]
                            : 0;
    if (game_type_ == kSkirmishGameSpace) d.set_checked("IDC_PRE_BUILT_BASE", false);
    if (win == kWinCommandHq) d.set_checked("IDC_PRE_BUILT_BASE", true);
    d.enable("IDC_PRE_BUILT_BASE", game_type_ != kSkirmishGameSpace && win != kWinCommandHq);
}

SkirmishOptionsSetup FrontEnd::read_skirmish_options(const GuiDialog& d) const {
    SkirmishOptionsSetup o = p_.skirmish_option_defaults;
    if (const GuiControl* c = d.get("IDC_SKIRMISH_CREDITS_SLIDER")) o.credits = c->value * kCreditStep;
    if (const GuiControl* c = d.get("IDC_ALLOW_HEROES")) o.heroes = c->checked;
    if (const GuiControl* c = d.get("IDC_ALLOW_STARTING_UNIT_PURCHASE")) o.starting_units = c->checked;
    if (const GuiControl* c = d.get("IDC_ALLOW_SUPER_WEAPONS")) o.super_weapons = c->checked;
    if (const GuiControl* c = d.get("IDC_PRE_BUILT_BASE")) o.prebuilt_base = c->checked;
    if (const GuiControl* c = d.get("IDC_WIN_CONDITION_COMBO"); c && c->selected >= 0 && static_cast<size_t>(c->selected) < skirmish_win_rows_.size())
        o.win_condition = skirmish_win_rows_[static_cast<size_t>(c->selected)];
    o.set = true;
    return o;
}

// The value statics beside the sliders: the credits amount and "Tech n" (TEXT_TECH_LEVEL_n). mcx4 t19 [port]: n = the
// slider value plus the faction's adjustment (the displayed level, so the label runs Min..Max_Custom_Tech_Level); which
// number retail's label shows is not recovered.
void FrontEnd::show_game_option_values(GuiDialog& d) const {
    if (const GuiControl* c = d.get("IDC_SKIRMISH_CREDITS_SLIDER")) d.set_text("IDC_SKIRMISH_CREDITS_VALUE", ascii32(std::to_string(c->value * kCreditStep)));
    auto tech = [&](const char* slider, const char* label) {
        if (const GuiControl* c = d.get(slider))
            d.set_text(label, text("TEXT_TECH_LEVEL_" + std::to_string(std::clamp(c->value + tech_range_.adjustment, 1, 5))));
    };
    tech("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER", "IDC_SKIRMISH_STARTING_TECH_LEVEL_VALUE");
    tech("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER", "IDC_SKIRMISH_MAX_TECH_LEVEL_VALUE");
}

// ui1 t07 [port] (legacy docs/re/UI.md 9.6.1: the map's start positions cap IDC_PLAYER_TEAM_n; the original's slot name rows are not
// recovered): one row per player the selected map takes (2..8). Slot 0 is the local player, slot 1 an AI, slots 2.. a
// "Closed" / "AI" choice (Closed first, so the default game stays one against one); teams 1..N. #435
// (docs/re/SKIRMISH_DEFAULT_TEAMS.md [H]): slot 0 team 1, slot 1 team 2 (the local team XOR 1), every later slot team 1
// (a new slot record's team is 0 and opening the slot does not set it).
// #435 (docs/re/SKIRMISH_DEFAULT_TEAMS.md [H]): the team row a slot opens on. The staging setup 0xf1230 gives the local
// record team 0 and the AI record team 0 XOR 1 (0 when there is only one team); a slot opened later gets a fresh record
// (0x2c1f0: team 0) whose team the open handler 0xf2690 leaves alone.
namespace {
int32_t skirmish_default_team(int32_t slot) { return slot == 1 ? 1 : 0; }
}  // namespace

void FrontEnd::fill_skirmish_slots(GuiDialog& d) {
    const GuiControl* list = d.get("IDC_STAGING_MAP_LIST");
    const SkirmishMapInfo* m = list && list->selected >= 0 && static_cast<size_t>(list->selected) < map_view_.size()
                                   ? &maps_[map_view_[static_cast<size_t>(list->selected)]]
                                   : nullptr;
    const uint32_t players = m ? (m->players ? m->players : m->max_players) : 2u;
    skirmish_slots_ = std::clamp(static_cast<int32_t>(players), 2, 8);
    // 0xfa1c0 [H]: each row is "%ls %d" of TEXT_MP_TEAM_NUMBER ("Team 1"); the bare number without that text.
    std::vector<std::u32string> teams;
    const std::u32string team_word = gui_->text_db() && gui_->text_db()->find("TEXT_MP_TEAM_NUMBER") ? text("TEXT_MP_TEAM_NUMBER") : std::u32string();
    for (int32_t t = 1; t <= skirmish_slots_; ++t)
        teams.push_back(team_word.empty() ? ascii32(std::to_string(t)) : team_word + U" " + ascii32(std::to_string(t)));
    char id[32];
    for (int32_t p = 0; p < 8; ++p) {
        const bool used = p < skirmish_slots_;
        for (const char* row : {"IDC_PLAYER_NAME_%d", "IDC_PLAYER_FACTION_%d", "IDC_PLAYER_COLOR_%d", "IDC_PLAYER_TEAM_%d"}) {
            std::snprintf(id, sizeof id, row, p);
            d.show(id, used);
        }
        if (!used) continue;
        std::snprintf(id, sizeof id, "IDC_PLAYER_NAME_%d", p);
        const GuiControl* name = d.get(id);
        // skm1 t06 (SKIRMISH_SETUP §1, staging open path 0xf1230): an AI slot picks its difficulty (slot +0x158) from
        // TEXT_EASY / MEDIUM / HARD_AI_PLAYER, Medium first; slots 2.. start TEXT_OPEN_PLAYER (no player) [port: slot 0 is the
        // local player, slot 1 always an AI].
        const std::u32string easy = text("TEXT_EASY_AI_PLAYER"), medium = text("TEXT_MEDIUM_AI_PLAYER"), hard = text("TEXT_HARD_AI_PLAYER");
        if (p == 0) d.set_items(id, {gui_->port_text(U"Player")}, 0);
        else if (p == 1) d.set_items(id, {easy, medium, hard}, name && name->items.size() == 3 ? std::clamp(name->selected, 0, 2) : 1);
        else d.set_items(id, {text("TEXT_OPEN_PLAYER"), easy, medium, hard}, name && name->items.size() == 4 ? std::clamp(name->selected, 0, 3) : 0);
        std::snprintf(id, sizeof id, "IDC_PLAYER_FACTION_%d", p);
        const GuiControl* fc = d.get(id);
        // modc t47 (SKIRMISH_SETUP §2.8): slot 0 = the profile's faction row; the AI slot = that row XOR 1, 0 when the list
        // has no such row [port: slots 2.. row p % 2].
        const auto nfac = static_cast<int32_t>(skirmish_factions_.size());
        const int32_t want = p == 0 ? local_faction_row_ : p == 1 ? (local_faction_row_ ^ 1) : p % 2;
        const int32_t fdefault = nfac == 0 ? -1 : want < nfac ? want : 0;
        const int32_t fsel = fc && fc->selected >= 0 && fc->items.size() == skirmish_factions_.size() ? fc->selected : fdefault;
        d.set_items(id, skirmish_factions_, fsel);
        std::snprintf(id, sizeof id, "IDC_PLAYER_TEAM_%d", p);
        const GuiControl* tc = d.get(id);
        const int32_t tsel = tc && tc->selected >= 0 && tc->items.size() == teams.size() ? tc->selected : skirmish_default_team(p);
        d.set_items(id, teams, tsel);
        if (skirmish_slot_open(d, p)) {  // 0xfe7c0 [H]: an Open slot's faction and team boxes are cleared (blank)
            for (const char* row : {"IDC_PLAYER_FACTION_%d", "IDC_PLAYER_TEAM_%d"}) {
                std::snprintf(id, sizeof id, row, p);
                d.set_selected(id, -1);
            }
        }
    }
    fill_skirmish_colours(d);
}

// Slots 2.. on their first row (TEXT_OPEN_PLAYER): no player.
bool FrontEnd::skirmish_slot_open(const GuiDialog& d, int32_t slot) const {
    if (slot < 2) return false;
    char id[32];
    std::snprintf(id, sizeof id, "IDC_PLAYER_NAME_%d", slot);
    const GuiControl* nm = d.get(id);
    return !nm || nm->selected < 1;
}

void FrontEnd::fill_skirmish(GuiDialog& d) {
    maps_ = p_.skirmish_maps ? p_.skirmish_maps() : std::vector<SkirmishMapInfo>{};
    colour_palette_ = p_.player_colors ? p_.player_colors() : std::vector<Rgba8>{};
    for (int32_t i = 0; i < 8; ++i) slot_colour_[i] = i;  // the default colour is the slot index
    // modc t47 (SKIRMISH_SETUP §2.8): the local slot opens on the profile's faction and colour; the AI slot takes colour 1,
    // or 2 when the local colour is 1 [port: slots 2.. keep their index].
    const SkirmishProfile prof = p_.skirmish_profile ? p_.skirmish_profile() : SkirmishProfile{};
    local_faction_row_ = 0;
    for (size_t i = 0; i < p_.skirmish_factions.size(); ++i)
        if (!prof.faction.empty() && p_.skirmish_factions[i].name == prof.faction) local_faction_row_ = static_cast<int32_t>(i);
    if (prof.colour >= 0 && prof.colour <= 8) {
        slot_colour_[0] = prof.colour;
        slot_colour_[1] = prof.colour == 1 ? 2 : 1;
    }
    custom_tab_ = false;  // the Official tab is active when the dialog opens
    fill_skirmish_game_types(d);
    fill_skirmish_maps(d);
    d.show("IDC_SELECT_OFFICIAL_MAPS", true);
    d.show("IDC_SELECT_CUSTOM_MAPS", true);
    std::vector<std::u32string> factions;
    for (const SkirmishFaction& f : p_.skirmish_factions)
        factions.push_back(!f.text_id.empty() && gui_->text_db() && gui_->text_db()->find(f.text_id) ? gui_->caption_text(f.text_id)
                                                                                                     : faction_label(f.name));
    skirmish_factions_ = std::move(factions);
    fill_skirmish_slots(d);
}

// the mod picker. The rows come from the host when the dialog opens; the selection starts on the row selected
// last, else the active row, else row 0 (the base game). Reports arrive through set_mod_report and are kept per row id.
void FrontEnd::fill_mods(GuiDialog& d) {
    mods_ = p_.mods ? p_.mods() : std::vector<ModPickerEntry>{};
    d.set_text("IDC_STATIC_MEDIUM", gui_->port_text(U"Mods"));
    d.set_text("IDC_PORT_MODS_LIST_TEXT", gui_->port_text(U"Installed"));
    d.set_text("IDC_PORT_MODS_REPORT_TEXT", gui_->port_text(U"Load report"));
    d.set_text("IDC_PORT_MODS_LAUNCH", gui_->port_text(U"Launch"));
    std::vector<std::u32string> rows;
    int32_t sel = -1, active = -1;
    for (size_t i = 0; i < mods_.size(); ++i) {
        rows.push_back(mods_[i].active ? mods_[i].label + gui_->port_text(U"  (running)") : mods_[i].label);
        if (sel < 0 && mod_chosen_ && mods_[i].id == mod_selected_) sel = static_cast<int32_t>(i);
        if (active < 0 && mods_[i].active) active = static_cast<int32_t>(i);
    }
    if (sel < 0) sel = active >= 0 ? active : (mods_.empty() ? -1 : 0);
    mod_selected_ = sel >= 0 ? mods_[static_cast<size_t>(sel)].id : std::string();
    mod_chosen_ = sel >= 0;
    d.set_items("IDC_PORT_MODS_LIST", std::move(rows), sel);
    show_mod_report(d);
}

void FrontEnd::show_mod_report(GuiDialog& d) {
    const std::vector<std::u32string>* lines = nullptr;
    for (const auto& r : mod_reports_)
        if (r.first == mod_selected_) lines = &r.second;
    bool listed = false, active = false;
    for (const ModPickerEntry& m : mods_)
        if (m.id == mod_selected_) listed = true, active = m.active;
    std::vector<std::u32string> items = lines ? *lines : std::vector<std::u32string>{gui_->port_text(U"Checking...")};
    d.set_items("IDC_PORT_MODS_REPORT", std::move(items), -1);
    d.enable("IDC_PORT_MODS_LAUNCH", lines != nullptr && listed && !active);
}

void FrontEnd::set_mod_report(std::string_view id, std::vector<std::u32string> lines) {
    bool stored = false;
    for (auto& r : mod_reports_)
        if (r.first == id) {
            r.second = std::move(lines);
            stored = true;
            break;
        }
    if (!stored) mod_reports_.emplace_back(std::string(id), std::move(lines));
    if (gui_ && id == mod_selected_)
        if (GuiDialog* d = gui_->find(kPortModsDialog)) show_mod_report(*d);
}

// #160: the benchmark screen. The rows come from the host when the dialog opens; the selection is kept between openings.
// A runnable row shows the last run's results (set_bench_results), one that cannot run shows its note.
void FrontEnd::fill_bench(GuiDialog& d) {
    bench_rows_ = p_.bench_scenes ? p_.bench_scenes() : std::vector<BenchMenuEntry>{};
    d.set_text("IDC_STATIC_MEDIUM", gui_->port_text(U"Benchmark"));
    d.set_text("IDC_PORT_BENCH_LIST_TEXT", gui_->port_text(U"Scenes"));
    d.set_text("IDC_PORT_BENCH_RESULTS_TEXT", gui_->port_text(U"Results"));
    d.set_text("IDC_PORT_BENCH_RUN", gui_->port_text(U"Run"));
    std::vector<std::u32string> rows;
    for (const BenchMenuEntry& r : bench_rows_) rows.push_back(r.label);
    if (bench_selected_ < 0 || static_cast<size_t>(bench_selected_) >= bench_rows_.size()) bench_selected_ = bench_rows_.empty() ? -1 : 0;
    d.set_items("IDC_PORT_BENCH_LIST", std::move(rows), bench_selected_);
    show_bench_results(d);
}

void FrontEnd::show_bench_results(GuiDialog& d) {
    const BenchMenuEntry* row =
        bench_selected_ >= 0 && static_cast<size_t>(bench_selected_) < bench_rows_.size() ? &bench_rows_[static_cast<size_t>(bench_selected_)] : nullptr;
    std::vector<std::u32string> items;
    if (row && !row->runnable) items = row->note;
    else if (!bench_results_.empty()) items = bench_results_;
    else items.push_back(gui_->port_text(U"Choose a scene and press Run. Escape stops a run."));
    d.set_items("IDC_PORT_BENCH_RESULTS", std::move(items), -1);
    d.enable("IDC_PORT_BENCH_RUN", row && row->runnable);
}

void FrontEnd::set_bench_results(std::vector<std::u32string> lines) {
    bench_results_ = std::move(lines);
    if (gui_)
        if (GuiDialog* d = gui_->find(kPortBenchDialog)) show_bench_results(*d);
}

namespace {
constexpr char kSaveKeySep = '\x1f';  // before each level of a group key path
}  // namespace

void FrontEnd::fill_saves(GuiDialog& d) {
    saves_ = p_.saves ? p_.saves() : std::vector<SaveGameInfo>{};
    if (!saves_.empty()) {  // [port: Gabriel] the newest save's groups open
        std::string path;
        for (const SaveGroupLevel& g : saves_.front().groups) {
            path += kSaveKeySep;
            path += g.key;
            if (std::find(saves_open_.begin(), saves_open_.end(), path) == saves_open_.end()) saves_open_.push_back(path);
        }
    }
    build_save_rows(d, -1, 0);
    d.show("IDC_CHECK_RECORDINGS", false);  // replays are not saved games [port]
}

void FrontEnd::build_save_rows(GuiDialog& d, int32_t selected, int32_t top) {
    // The tree in provider order (newest first): a group sits where its first save is.
    struct Node {
        std::string path;
        const SaveGroupLevel* level = nullptr;
        uint32_t count = 0;
        std::vector<std::pair<int32_t, int32_t>> kids;  // {node, -1} or {-1, save}
    };
    std::vector<Node> nodes(1);
    for (size_t si = 0; si < saves_.size(); ++si) {
        size_t cur = 0;
        ++nodes[0].count;
        for (const SaveGroupLevel& g : saves_[si].groups) {
            const std::string path = nodes[cur].path + kSaveKeySep + g.key;
            size_t next = 0;
            for (const auto& k : nodes[cur].kids)
                if (k.first >= 0 && nodes[static_cast<size_t>(k.first)].path == path) next = static_cast<size_t>(k.first);
            if (next == 0) {
                next = nodes.size();
                nodes[cur].kids.emplace_back(static_cast<int32_t>(next), -1);
                Node n;
                n.path = path;
                n.level = &g;
                nodes.push_back(std::move(n));
            }
            cur = next;
            ++nodes[cur].count;
        }
        nodes[cur].kids.emplace_back(-1, static_cast<int32_t>(si));
    }
    save_rows_.clear();
    std::vector<std::u32string> items;
    std::vector<std::string> icons;
    std::vector<uint8_t> indent;
    auto emit = [&](auto& self, size_t n, uint8_t depth) -> void {
        for (const auto& k : nodes[n].kids) {
            if (k.second >= 0) {
                const SaveGameInfo& s = saves_[static_cast<size_t>(k.second)];
                save_rows_.push_back({k.second, {}});
                items.push_back(s.label.empty() ? utf8_to_utf32(s.name) : s.label);  // t13: names are UTF-8
                icons.push_back(s.icon);
                indent.push_back(depth);
                continue;
            }
            const Node& g = nodes[static_cast<size_t>(k.first)];
            const bool open = std::find(saves_open_.begin(), saves_open_.end(), g.path) != saves_open_.end();
            save_rows_.push_back({-1, g.path});
            items.push_back((open ? std::u32string(U"[-] ") : std::u32string(U"[+] ")) + g.level->label + U"  (" +
                            ascii32(std::to_string(g.count)) + U")");
            icons.push_back(g.level->icon);
            indent.push_back(depth);
            if (open) self(self, static_cast<size_t>(k.first), static_cast<uint8_t>(std::min(depth + 1, 255)));
        }
    };
    emit(emit, 0, 0);
    d.set_items("IDC_SAVE_GAME_LIST", std::move(items), selected);
    if (GuiControl* c = d.get("IDC_SAVE_GAME_LIST")) {
        c->item_icons = std::move(icons);
        c->item_indent = std::move(indent);
    }
    if (top > 0 && gui_) gui_->scroll_list_to(d, "IDC_SAVE_GAME_LIST", top);
}

int32_t FrontEnd::row_save(int32_t row) const {
    if (row < 0 || static_cast<size_t>(row) >= save_rows_.size()) return -1;
    const int32_t s = save_rows_[static_cast<size_t>(row)].save;
    return s >= 0 && static_cast<size_t>(s) < saves_.size() ? s : -1;
}

int32_t FrontEnd::selected_save(const GuiDialog& d) const {
    const GuiControl* l = d.get("IDC_SAVE_GAME_LIST");
    return l ? row_save(l->selected) : -1;
}

bool FrontEnd::toggle_save_group(GuiDialog& d, int32_t row) {
    if (row < 0 || static_cast<size_t>(row) >= save_rows_.size() || save_rows_[static_cast<size_t>(row)].save >= 0) return false;
    const std::string path = save_rows_[static_cast<size_t>(row)].group;
    if (std::find(saves_open_.begin(), saves_open_.end(), path) != saves_open_.end()) {
        // closing a group closes the groups inside it too
        std::erase_if(saves_open_, [&path](const std::string& o) {
            return o.compare(0, path.size(), path) == 0 && (o.size() == path.size() || o[path.size()] == kSaveKeySep);
        });
    } else {
        saves_open_.push_back(path);
    }
    const GuiControl* l = d.get("IDC_SAVE_GAME_LIST");
    build_save_rows(d, row, l ? l->top : 0);
    return true;
}

void FrontEnd::refresh_saves() {
    if (!gui_) return;
    for (const char* n : {kSave, kLoad})
        if (GuiDialog* d = gui_->find(n)) fill_saves(*d);
}

void FrontEnd::fill_audio(GuiDialog& d, const AudioVolumes& v) {
    d.set_value("IDC_SLIDER_MASTER_VOLUME", to100(v.master));
    d.set_value("IDC_SLIDER_SOUND_EFFECTS_VOLUME", to100(v.sfx));
    d.set_value("IDC_SLIDER_DIALOG_VOLUME", to100(v.speech));
    d.set_value("IDC_SLIDER_MUSIC_VOLUME", to100(v.music));
    d.set_checked("IDC_USE_MOVIE_SUBTITLES", v.subtitles);
    d.set_items("IDC_AUDIO_3D_TECHNOLOGY_COMBOBOX", {U"miniaudio"}, 0);  // [port] one backend
}

AudioVolumes FrontEnd::read_audio(const GuiDialog& d) const {
    AudioVolumes v = audio_before_;
    if (const GuiControl* c = d.get("IDC_SLIDER_MASTER_VOLUME")) v.master = to01(c->value);
    if (const GuiControl* c = d.get("IDC_SLIDER_SOUND_EFFECTS_VOLUME")) v.sfx = to01(c->value);
    if (const GuiControl* c = d.get("IDC_SLIDER_DIALOG_VOLUME")) v.speech = to01(c->value);
    if (const GuiControl* c = d.get("IDC_SLIDER_MUSIC_VOLUME")) v.music = to01(c->value);
    if (const GuiControl* c = d.get("IDC_USE_MOVIE_SUBTITLES")) v.subtitles = c->checked;
    return v;
}

void FrontEnd::fill_video(GuiDialog& d) {
    const VideoSettings v = p_.video ? p_.video() : VideoSettings{};
    d.set_items("IDC_RESOLUTION_LIST", v.resolutions, v.resolution);
    // [port] the list holds every mode at every refresh rate: open it on the current one, kept in range so a mode near
    // the end (the desktop's own, the largest) still fills the list with the sizes below it (QA U10).
    if (const GuiControl* l = d.get("IDC_RESOLUTION_LIST"); l && l->selected > 0) gui_->scroll_list_to(d, "IDC_RESOLUTION_LIST", l->selected - 3);
    // [port: Gabriel] the shipped "Run in window" check gives way to the display mode list in its row (WindowMode order).
    d.show("IDC_WINDOWED_MODE", false);
    d.set_items("IDC_PORT_WINDOW_MODE",
                {gui_->port_text(U"Fullscreen"), gui_->port_text(U"Borderless fullscreen"), gui_->port_text(U"Windowed")},
                static_cast<int32_t>(v.window_mode));
    d.set_items("IDC_PORT_UI_SCALE", percent_items(*gui_, kUiScaleChoices), static_cast<int32_t>(ui_scale_row(v.ui_scale)));
    // [port: Gabriel 2026-11-13] the shipped "V-sync enabled" check is gone: the V-Sync Mode list's Off row turns it off.
    d.show("IDC_VSYNC_ENABLED", false);
    d.set_checked("IDC_WIDESCREEN", v.widescreen);  // [port: Gabriel 2026-12-08] off: a 4:3 frame stretched across the window (retail); on: the window's own shape
    d.show("IDC_HARDWARE_MOUSE", false);  // [port: Gabriel 2026-11-13] the option is gone: the game always draws its own cursor
    // [port: Gabriel] Display / Graphics split: this dialog is Display. Anti-Aliasing and Detail Level (and the Advanced and
    // Auto Detect buttons) belong to Graphics: their rows are hidden and the rows under them move up into the space.
    d.set_text("IDC_STATIC_MEDIUM", gui_->port_text(U"Display"));
    d.show("IDC_ADVANCED", false);
    d.show("IDC_AUTO_DETECT", false);
    for (size_t i = 0; i < d.size(); ++i) {
        GuiControl& c = d[i];
        if (!c.def) continue;
        if (c.def->y >= kDisplayMovedRowsTop && c.def->y < kDisplayMovedRowsEnd) c.visible = false;
        else if (c.def->y >= kDisplayMovedRowsEnd && c.def->y < kDisplayRowsBelowEnd) c.offset.y = kDisplayRowsUp;
    }
    d.set_value("IDC_GAMMA_SLIDER", v.gamma);
    d.set_text("IDC_PORT_GAMMA_VALUE", value_text(v.gamma));
    d.set_text("IDC_DEVICE_DESC_STATIC", v.device);
    d.set_items("IDC_PORT_VSYNC_MODE",
                {gui_->port_text(U"Off (no v-sync)"), gui_->port_text(U"Standard (FIFO)"),
                 gui_->port_text(v.mailbox_available ? U"Low latency (Mailbox)" : U"Mailbox (not on this driver)")},
                v.vsync ? static_cast<int32_t>(v.vsync_mode) + 1 : 0);
    // [port: Gabriel 2026-11-13] Off / Display refresh rate / Custom, the Custom cap picked with the slider under the list.
    d.set_items("IDC_PORT_FRAME_CAP", {text_or_port(gui_->text_db(), "TEXT_OFF", U"Off"), gui_->port_text(U"Display refresh rate"), gui_->port_text(U"Custom")},
                v.frame_cap == 0 ? kFrameCapRowOff : v.frame_cap == kFrameCapDisplay ? kFrameCapRowDisplay : kFrameCapRowCustom);
    const int32_t custom_cap = std::clamp(v.frame_cap > 0 ? v.frame_cap : kFrameCapCustomDefault, kFrameCapCustomMin, kFrameCapCustomMax);
    d.set_range("IDC_PORT_FRAME_CAP_SLIDER", kFrameCapCustomMin, kFrameCapCustomMax);
    d.set_value("IDC_PORT_FRAME_CAP_SLIDER", custom_cap);
    d.set_text("IDC_PORT_FRAME_CAP_VALUE", fps_text(*gui_, custom_cap));
    use_ui_font(d, {"IDC_PORT_VSYNC_MODE", "IDC_PORT_FRAME_CAP", "IDC_PORT_WINDOW_MODE", "IDC_PORT_UI_SCALE"});
    for (const char* id : {"IDC_PORT_VSYNC_MODE", "IDC_PORT_FRAME_CAP", "IDC_PORT_WINDOW_MODE"})
        if (GuiControl* combo = d.get(id)) combo->fit_combo_text = true;
    d.set_text("IDC_PORT_DISPLAY_INFO", gui_->port_text(v.display_info));
    // t47 [port]: the value column (143..175) sits inside the shipped caption box (41..187):
    // the caption ends where its value starts and is narrowed to fit, or a long one runs under the number.
    for (const char* id : {"IDC_PORT_GAMMA_VALUE"}) {
        const GuiControl* value = d.get(id);
        if (!value || !value->def) continue;
        for (size_t i = 0; i < d.size(); ++i) {
            GuiControl& c = d[i];
            if (c.type != GuiGadgetType::Text || !c.def || &c == value || c.def->w <= 0 || std::abs(c.def->y - value->def->y) > 1) continue;
            if (c.def->x < value->def->x && c.def->x + c.def->w > value->def->x)
                c.scale.x = static_cast<float>(value->def->x - c.def->x - 2) / static_cast<float>(c.def->w);
        }
    }
}

void FrontEnd::fill_advanced_video(GuiDialog& d, const AdvancedVideoSettings& s) {
    // [port: Gabriel] Display / Graphics split: this dialog is Graphics. It holds the Detail Level list (a preset for the seven
    // lists under it) and the Anti-Aliasing list that were in the Video dialog, and the Upscaler / Upscaler Quality lists. The shipped Auto Detect button is removed
    // (Gabriel, 2026-11-13).
    d.set_text("IDC_STATIC_MEDIUM", gui_->port_text(U"Graphics"));
    d.show("IDC_AUTO_DETECT", false);
    std::vector<std::u32string> quality;
    for (const LevelChoice& q : kLevels4) quality.push_back(text_or_port(gui_->text_db(), q.key, q.label));
    quality.push_back(gui_->port_text(U"Custom"));
    d.set_items("IDC_PORT_DETAIL_LEVEL", std::move(quality), static_cast<int32_t>(quality_level(s)));
    const int32_t aa = p_.video ? p_.video().anti_alias : VideoSettings{}.anti_alias;
    d.set_items("IDC_PORT_ANTI_ALIASING", level_items(*gui_, kAntiAliasChoices), static_cast<int32_t>(level_index(kAntiAliasChoices, aa)));
    // [port: Gabriel 2026-11-13] the upscaler type and its quality level, two lists apart from Anti-aliasing
    const VideoSettings vs = p_.video ? p_.video() : VideoSettings{};
    d.set_items("IDC_PORT_UPSCALER", level_items(*gui_, kUpscalerChoices), static_cast<int32_t>(level_index(kUpscalerChoices, vs.upscaler)));
    d.set_items("IDC_PORT_UPSCALE_QUALITY", upscale_quality_items(*gui_, vs.upscaler),
                static_cast<int32_t>(level_index(kUpscaleQualityChoices, vs.upscale_quality)));
    use_ui_font(d, {"IDC_PORT_DETAIL_LEVEL", "IDC_PORT_ANTI_ALIASING", "IDC_PORT_UPSCALER", "IDC_PORT_UPSCALE_QUALITY"});
    for (const AdvLevel& l : kAdvLevels) {
        hide_slider(d, l.slider);
        d.set_items(l.combo, level_items(*gui_, l.choices), static_cast<int32_t>(level_index(l.choices, s.*l.field)));
        use_ui_font(d, {l.combo});
        const GuiControl* combo = d.get(l.combo);
        if (GuiControl* label = d.get(l.label); label && label->def && combo && combo->def)
            label->offset.y = static_cast<float>(label->def->y - 3 - combo->def->y);  // the shipped title sat 3 below its slider
    }
    for (const AdvCheck& c : kAdvChecks) d.set_checked(c.id, s.*c.field);
    std::vector<std::u32string> af;
    int32_t af_sel = 0;
    for (size_t i = 0; i < std::size(kAnisotropyChoices); ++i) {
        const int32_t a = kAnisotropyChoices[i];
        af.push_back(a == 0 ? gui_->port_text(U"Off") : ascii32(std::to_string(a) + "x"));
        if (a == s.anisotropy) af_sel = static_cast<int32_t>(i);
    }
    d.set_items("IDC_PORT_ANISOTROPY", std::move(af), af_sel);
    // [port: Gabriel] Render Scale: the listed percentages; a stored value that is not one of them is listed too (selected).
    std::vector<std::u32string> rs;
    int32_t rs_sel = -1;
    for (size_t i = 0; i < std::size(kRenderScaleChoices); ++i) {
        const int32_t r = kRenderScaleChoices[i];
        rs.push_back(ascii32(std::to_string(r) + (r == 100 ? "% (native)" : "%")));
        if (r == s.render_scale) rs_sel = static_cast<int32_t>(i);
    }
    if (rs_sel < 0) {
        rs.push_back(ascii32(std::to_string(s.render_scale) + "%"));
        rs_sel = static_cast<int32_t>(rs.size() - 1);
    }
    d.set_items("IDC_PORT_RENDER_SCALE", std::move(rs), rs_sel);
    d.set_checked("IDC_PORT_AMBIENT_OCCLUSION", s.ambient_occlusion);
    use_ui_font(d, {"IDC_PORT_ANISOTROPY", "IDC_PORT_RENDER_SCALE"});
    enable_upscale_rows(*gui_, d);
    // QA D8 [port]: the check rows are widened up to the combo column, so "Heat Distortion" is not narrowed to fit 152 units.
    for (const AdvCheck& k : kAdvChecks)
        if (GuiControl* c = d.get(k.id); c && c->def->w > 0) c->scale.x = kAdvCheckWidth / static_cast<float>(c->def->w);
}

AdvancedVideoSettings FrontEnd::read_advanced_video(const GuiDialog& d) const {
    AdvancedVideoSettings s = p_.advanced_video ? p_.advanced_video() : AdvancedVideoSettings{};
    // A list still on the level the stored value falls in keeps that exact value (an older profile's 55 is not rewritten to 75).
    for (const AdvLevel& l : kAdvLevels)
        if (const std::optional<size_t> row = picked(d, l.combo, l.choices.size()); row && *row != level_index(l.choices, s.*l.field))
            s.*l.field = l.choices[*row].value;
    for (const AdvCheck& k : kAdvChecks)
        if (const GuiControl* c = d.get(k.id)) s.*k.field = c->checked;
    if (const GuiControl* c = d.get("IDC_PORT_ANISOTROPY"); c && c->selected >= 0 && static_cast<size_t>(c->selected) < std::size(kAnisotropyChoices))
        s.anisotropy = kAnisotropyChoices[static_cast<size_t>(c->selected)];
    // The extra row of an unlisted stored value (past the choices) keeps that value.
    if (const GuiControl* c = d.get("IDC_PORT_RENDER_SCALE"); c && c->selected >= 0 && static_cast<size_t>(c->selected) < std::size(kRenderScaleChoices))
        s.render_scale = kRenderScaleChoices[static_cast<size_t>(c->selected)];
    if (const GuiControl* c = d.get("IDC_PORT_AMBIENT_OCCLUSION")) s.ambient_occlusion = c->checked;
    return s;
}

float scroll_speed_option_from_slider(int32_t slider) {
    const int32_t v = std::clamp(slider, 0, 100);
    constexpr int32_t d = kDefaultScrollSpeedSlider;
    if (v <= d) return static_cast<float>(v) / static_cast<float>(d);
    return 1.0f + 2.0f * static_cast<float>(v - d) / static_cast<float>(100 - d);
}

void FrontEnd::fill_gameplay(GuiDialog& d, const GameplaySettings& g) {
    d.set_value("IDC_GAME_SPEED_SLIDER", g.game_speed);
    d.set_value("IDC_STRATEGIC_GAME_SPEED_SLIDER", g.strategic_speed);
    d.set_value("IDC_SCROLL_SPEED_SLIDER", g.scroll_speed);
    d.set_checked("IDC_AUTORESOLVE", g.auto_resolve);
    d.set_checked("IDC_DELAY_TOOLTIPS", g.delay_tooltips);
    d.set_checked("IDC_ABSOLUTE_SCROLLING", g.absolute_scroll);
    d.set_checked("IDC_ALTERNATE_MOUSE_CONTROLS", g.alternate_mouse);
    d.set_checked("IDC_RIGHT_BUTTON_SCROLL", g.right_button_scroll);
    d.set_checked("IDC_BOTH_MOUSE_BUTTONS_ROTATE", g.both_buttons_rotate);
    d.set_checked("IDC_SIMPLIFIED_FACTION_COLORS", g.simplified_colors);
    d.set_checked("IDC_ABILITIES_DEFAULT_TO_AUTOFIRE", g.abilities_autofire);
    const char* radios[3] = {"IDC_RADIO_EASY", "IDC_RADIO_MEDIUM", "IDC_RADIO_HARD"};
    d.set_checked(radios[std::clamp(g.difficulty, 0, 2)], true);
    // the radios keep their empty .rc captions; IDC_RADIO_BLANK / 2 / 3 next to them carry the difficulty names.
}

GameplaySettings FrontEnd::read_gameplay(const GuiDialog& d) const {
    GameplaySettings g;
    auto val = [&](const char* id, int32_t& out) {
        if (const GuiControl* c = d.get(id)) out = c->value;
    };
    auto chk = [&](const char* id, bool& out) {
        if (const GuiControl* c = d.get(id)) out = c->checked;
    };
    val("IDC_GAME_SPEED_SLIDER", g.game_speed);
    val("IDC_STRATEGIC_GAME_SPEED_SLIDER", g.strategic_speed);
    val("IDC_SCROLL_SPEED_SLIDER", g.scroll_speed);
    chk("IDC_AUTORESOLVE", g.auto_resolve);
    chk("IDC_DELAY_TOOLTIPS", g.delay_tooltips);
    chk("IDC_ABSOLUTE_SCROLLING", g.absolute_scroll);
    chk("IDC_ALTERNATE_MOUSE_CONTROLS", g.alternate_mouse);
    chk("IDC_RIGHT_BUTTON_SCROLL", g.right_button_scroll);
    chk("IDC_BOTH_MOUSE_BUTTONS_ROTATE", g.both_buttons_rotate);
    chk("IDC_SIMPLIFIED_FACTION_COLORS", g.simplified_colors);
    chk("IDC_ABILITIES_DEFAULT_TO_AUTOFIRE", g.abilities_autofire);
    g.difficulty = difficulty_of(d);
    return g;
}

void FrontEnd::fill_keyboard(GuiDialog& d) {
    const int32_t page = keyboard_page(d.name());
    const char* radios[5] = {"IDC_KEYBOARD_OPTIONS_1", "IDC_KEYBOARD_OPTIONS_2", "IDC_KEYBOARD_OPTIONS_3",
                             "IDC_KEYBOARD_OPTIONS_4", "IDC_KEYBOARD_OPTIONS_5"};
    if (page >= 0) d.set_checked(radios[page], true);
    for (size_t i = 0; i < d.size(); ++i) {
        GuiControl& c = d[i];
        if (c.type != GuiGadgetType::EditBox) continue;
        const int32_t slot = keyboard_edit_slot(c.id());
        c.read_only = true;
        c.key_capture = slot >= 0;
        c.text = slot >= 0 ? hotkey_label(keys_work_.binding(static_cast<uint16_t>(slot)), gui_->text_db()) : std::u32string();
        if (slot < 0) c.enabled = false;
    }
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

void FrontEnd::setup(GuiDialog& d) {
    const std::string_view n = d.name();
    if (ascii_iequals(n, kMain)) {
        d.show("IDC_MAIN_MENU_PLAY_DEMO", p_.demo);
        d.show("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES", !p_.demo);
        close_multiplayer_gap(d);
    } else if (ascii_iequals(n, kSingle)) {
        d.set_items("IDC_HINT_LIST", {});  // hidden until a button is hovered (legacy docs/re/UI.md §4.5 "Hint list")
        d.show("IDC_HINT_LIST", false);
        d.show("IDC_DEBUG_LOAD_SKIRMISH_MAP_BUTTON", false);
        d.enable("IDC_NEW_CAMPAIGN_BUTTON", !menu_.story.empty());
        d.enable("IDC_CUSTOM_CAMPAIGN_BUTTON", !menu_.custom.empty());
    } else if (ascii_iequals(n, kCampaignSelect)) {
        d.set_value("IDC_CAMPAIGN_DIFFICULTY_SLIDER", 1);
        fill_campaign_select(d);
    } else if (ascii_iequals(n, kMainCampaign)) {  // #452: the opener 0xc4d90 [H]
        d.show("IDC_DIALOG_CLOSE_BUTTON", false);
        d.show("IDC_LOAD_FACTION_A_PROGRESS", false);
        d.set_checked("IDC_RADIO_MEDIUM", true);  // difficulty 1
        main_campaign_started_ = false;
    } else if (ascii_iequals(n, kCustomStaging)) {
        d.set_checked("IDC_RADIO_CUSTOM_MEDIUM", true);
        for (int32_t i = 0; i < 3; ++i) {
            const char* labels[3] = {"IDC_DIFFICULTY1", "IDC_DIFFICULTY2", "IDC_DIFFICULTY3"};
            d.set_text(labels[i], text(kDifficultyKeys[i]));
        }
        fill_custom_staging(d);
    } else if (ascii_iequals(n, kSkirmish)) {
        fill_skirmish(d);
    } else if (ascii_iequals(n, kAdvanced)) {  // the accepted values, else the defaults
        fill_game_options(d, game_options_stored_ ? game_options_ : p_.game_option_defaults);
        options_changed_ = game_options_.set;  // flag 0x20 stays set until Defaults or a campaign start
    } else if (ascii_iequals(n, kSkirmishAdvanced)) {  // the accepted values, else the defaults
        fill_skirmish_options(d, skirmish_options_.set ? skirmish_options_ : p_.skirmish_option_defaults);
    } else if (ascii_iequals(n, kTutorial)) {
        std::vector<std::u32string> items;
        for (const CampaignSetInfo& s : menu_.tutorials) items.push_back(text(s.text_id.empty() ? s.set : s.text_id));
        d.set_items("IDC_STAGING_MAP_LIST", std::move(items), menu_.tutorials.empty() ? -1 : 0);
        fill_tutorial_description(d);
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
    } else if (is_port_controls(n)) {
        fill_port_controls(d, p_.camera_settings ? p_.camera_settings() : CameraSettings{});
    } else if (ascii_iequals(n, kPortModsDialog)) {
        fill_mods(d);
    } else if (ascii_iequals(n, kPortBenchDialog)) {
        fill_bench(d);
    } else if (ascii_iequals(n, kAudio)) {
        audio_before_ = p_.audio ? p_.audio() : AudioVolumes{};
        fill_audio(d, audio_before_);
    } else if (ascii_iequals(n, kVideo)) {
        fill_video(d);
    } else if (ascii_iequals(n, kAdvancedVideo)) {
        fill_advanced_video(d, current_advanced(p_, p_.video ? p_.video() : VideoSettings{}));
    } else if (ascii_iequals(n, kGameplay)) {
        fill_gameplay(d, p_.gameplay ? p_.gameplay() : GameplaySettings{});
    } else if (keyboard_page(n) >= 0) {
        fill_keyboard(d);
    } else if (ascii_iequals(n, kSave) || ascii_iequals(n, kLoad)) {
        fill_saves(d);
        if (ascii_iequals(n, kSave)) {  // N1 / t09: a game that cannot be saved now shows why instead of a name
            const std::u32string why = p_.save_blocker ? p_.save_blocker() : std::u32string();
            save_blocked_ = !why.empty();
            d.enable("IDC_SAVE_GAME_BUTTON", !save_blocked_);
            d.enable("IDC_SAVE_GAME_NAME_EDIT", !save_blocked_);
            d.set_text("IDC_SAVE_GAME_NAME_EDIT", why);
        }
    } else if (ascii_iequals(n, kQuit) || (ascii_iequals(n, kSuggestBox) && quit_action_ == "suggest_tutorial")) {
        const bool overwrite = quit_action_ == "overwrite", del = quit_action_ == "delete";
        const bool rebind = quit_action_ == "rebind", suggest = quit_action_ == "suggest_tutorial";
        d.set_text("IDC_CAPTION", overwrite ? text_or("TEXT_SAVE_CONFIRM", U"Overwrite Save Game?")
                                  : del     ? text_or("TEXT_DELETE_CONFIRM", U"Delete saved game?")
                                  : rebind  ? text_or("TEXT_KEYBOARD_OPTIONS", U"Keyboard")
                                  : suggest ? text_or("TEXT_SUGGEST_TUTORIAL", U"Would you like to play the tutorial first?")
                                  : quit_action_ == "main"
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
        if (overwrite || del) {  // N1 / t09: the save the question is about
            d.set_text("IDC_USER_TEXT_STRING_1", utf8_to_utf32(confirm_save_));
            d.show("IDC_USER_TEXT_STRING_1", true);
        }
        if (rebind && rebind_other_ >= 0 && rebind_slot_ >= 0) {  // UI5 t09 (legacy docs/re/UI.md §4.3 Capture): retail's two lines
            auto action = [&](int32_t slot) {
                const auto s = static_cast<uint16_t>(slot);
                const char* id = hotkey_action_text_id(s);
                return id ? text_or(id, hotkey_action_label(s)) : gui_->port_text(hotkey_action_label(s));
            };
            const std::u32string key = hotkey_label(rebind_key_, gui_->text_db());
            std::u32string line1 = text_or("TEXT_KEYBIND_WARNING_0", U"##0 is already assigned to the game command ##1.");
            std::u32string line2 = text_or("TEXT_KEYBIND_WARNING_1", U"Do you want to re-assign ##0 to game command ##2?");
            d.set_text("IDC_USER_TEXT_STRING_1", replace_all(replace_all(std::move(line1), U"##0", key), U"##1", action(rebind_other_)));
            d.set_text("IDC_USER_TEXT_STRING_2", replace_all(replace_all(std::move(line2), U"##0", key), U"##2", action(rebind_slot_)));
            d.show("IDC_USER_TEXT_STRING_1", true);
            d.show("IDC_USER_TEXT_STRING_2", true);
        }
    } else if (ascii_iequals(n, kPause)) {
        // #1095: the shipped layout's empty row between Options and Quit Game stays, as retail draws it (GUIDialogs.rc has
        // no control there [H]; retail capture [M]).
        d.enable("IDC_SAVE_GAME", in_game_);
    }
}

// ---- t12: resolution-change confirmation ------------------------------------------------------------------------
void FrontEnd::show_confirm_countdown(GuiDialog& d) {
    const int32_t secs = static_cast<int32_t>(std::ceil(std::max(0.0, res_deadline_ - now_)));
    if (secs == res_shown_) return;
    res_shown_ = secs;
    std::u32string t = text_or("TEXT_REVERTING_IN_X_SECONDS", U"Reverting in %d seconds.");
    const std::u32string num = ascii32(std::to_string(secs));
    if (const size_t at = t.find(U"%d"); at != std::u32string::npos) t.replace(at, 2, num);
    d.set_text("IDC_USER_TEXT_STRING_2", t);
}

void FrontEnd::begin_resolution_confirm(const VideoSettings& applied, int32_t previous_resolution, std::vector<MenuAction>& out) {
    res_keep_ = applied;
    res_keep_.unconfirmed = false;
    res_revert_ = res_keep_;
    res_revert_.resolution = previous_resolution;
    MenuAction a = act(MenuAction::Kind::ApplyVideo);  // applied now, stored only when kept
    a.video = applied;
    a.video.unconfirmed = true;
    out.push_back(std::move(a));
    GuiDialog* d = push(kResConfirm);
    if (!d) {  // no confirmation box in the script: keep (nothing to ask with)
        end_resolution_confirm(true, out);
        return;
    }
    res_confirm_ = true;
    res_deadline_ = now_ + kResolutionConfirmSeconds;
    res_shown_ = -1;
    d->set_text("IDC_CAPTION", text_or("TEXT_VIDEO_OPTIONS", U"Video"));
    d->set_text("IDC_USER_TEXT_STRING_1",
                text_or("TEXT_RESOLUTION_CHANGED_CONFIRMATION", U"Your screen resolution has been changed.  Do you want to keep these settings?"));
    d->set_text("IDC_DIALOG_BOX_BUTTON_LEFT", text_or("TEXT_BUTTON_YES", U"Yes"));
    d->set_text("IDC_DIALOG_BOX_BUTTON_RIGHT", text_or("TEXT_BUTTON_NO", U"No"));
    d->show("IDC_USER_TEXT_STRING_3", false);
    show_confirm_countdown(*d);
}

void FrontEnd::end_resolution_confirm(bool keep, std::vector<MenuAction>& out) {
    const bool was_open = res_confirm_;
    res_confirm_ = false;
    if (was_open && top() == kResConfirm) pop();
    MenuAction a = act(MenuAction::Kind::ApplyVideo);
    a.video = keep ? res_keep_ : res_revert_;
    out.push_back(std::move(a));
    if (!keep)  // the video dialog underneath (Apply, not OK) shows the restored selection again
        if (GuiDialog* v = gui_->find(kVideo)) {
            v->set_selected("IDC_RESOLUTION_LIST", res_revert_.resolution);
            if (GuiControl* l = v->get("IDC_RESOLUTION_LIST"); l && l->selected > 0) l->top = std::max(0, l->selected - 3);
        }
}

void FrontEnd::on_cancel(const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog;
    if (res_confirm_ && ascii_iequals(n, kResConfirm)) {  // Esc = No
        end_resolution_confirm(false, out);
        return;
    }
    if (ascii_iequals(n, kResConfirm)) return;  // a late Esc after the dialog already answered
    if (ascii_iequals(n, kMain)) return;  // Esc on the main menu does nothing [port]
    // #1104: a load dialog has no cancel; LoadScreen owns it until Begin. Closing it here left the battle loaded with the
    // story never started (no Begin, so no crawl, cinematic or HUD).
    if (is_load_screen_dialog(n)) return;
    if (ascii_iequals(n, kPause)) {
        close_pause_menu();
        out.push_back(act(MenuAction::Kind::ResumeGame));
        return;
    }
    if (ascii_iequals(n, kSingle) || ascii_iequals(n, kOptions) || ascii_iequals(n, kPortModsDialog) || ascii_iequals(n, kPortBenchDialog)) {
        go(kMain);
        return;
    }
    if (ascii_iequals(n, kTutorial)) {  // Esc = its Cancel button (opened from the main menu)
        go(kMain);
        return;
    }
    if (ascii_iequals(n, kCampaignSelect) || ascii_iequals(n, kMainCampaign) || ascii_iequals(n, kCustomStaging) ||
        ascii_iequals(n, kSkirmish)) {
        go(kSingle);
        return;
    }
    if (keyboard_page(n) >= 0) {  // UI5 t09 (legacy docs/re/UI.md §4.3 Capture): a field in capture goes back to its applied key
        if (GuiDialog* d = gui_->find(n); d && d->focus_index() >= 0) {
            const GuiControl& c = (*d)[static_cast<size_t>(d->focus_index())];
            const int32_t slot = c.type == GuiGadgetType::EditBox ? keyboard_edit_slot(c.id()) : -1;
            if (slot >= 0) {
                const auto s = static_cast<uint16_t>(slot);
                keys_work_.bind(s, p_.hotkeys ? p_.hotkeys->binding(s) : HotkeyTable{}.binding(s));
                d->clear_focus();
                fill_keyboard(*d);
                return;
            }
        }
        keys_dirty_ = false;  // otherwise the dialog closes like Back: nothing applied, no question
        pop();
        return;
    }
    if (ascii_iequals(n, kQuit) && quit_action_ == "rebind") {  // Esc = Cancel: keep editing
        quit_action_.clear();
        rebind_slot_ = rebind_other_ = -1;
    }
    // #452 [port] (docs/DECISIONS.md "Front-end and skirmish choices", New Campaign) Esc on the tutorial question closes it
    // (back to the single player menu); it was asked, so it is not asked again.
    if ((ascii_iequals(n, kQuit) || ascii_iequals(n, kSuggestBox)) && quit_action_ == "suggest_tutorial") quit_action_.clear();
    if (ascii_iequals(n, kAudio)) {
        out.push_back(act(MenuAction::Kind::PreviewAudio));
        out.back().audio = audio_before_;
        out.push_back(act(MenuAction::Kind::StopAudioTest));  // #62 t01: dialog event 0 -> 0x81bd0
    }
    pop();  // sub-dialogs return to what opened them
    if (ascii_iequals(n, kQuit)) back_to_pause_menu();  // #1095: Esc = No
}

void FrontEnd::on_change(const GuiEvent& e, std::vector<MenuAction>& out) {
    GuiDialog* d = gui_->find(e.dialog);
    if (!d) return;
    const std::string_view n = e.dialog;
    if (ascii_iequals(n, kPortModsDialog)) {  // a picker row selected -> its report (cached, else the host checks it)
        if (e.control == "IDC_PORT_MODS_LIST" && e.kind == GuiEvent::Kind::SelectionChanged && e.value >= 0 &&
            static_cast<size_t>(e.value) < mods_.size() && mods_[static_cast<size_t>(e.value)].id != mod_selected_) {
            mod_selected_ = mods_[static_cast<size_t>(e.value)].id;
            show_mod_report(*d);
            MenuAction a = act(MenuAction::Kind::CheckMod);
            a.mod = mod_selected_;
            out.push_back(std::move(a));
        }
        return;
    }
    if (ascii_iequals(n, kPortBenchDialog)) {  // #160: a row selected -> its results or note, Run on / off
        if (e.control == "IDC_PORT_BENCH_LIST" && e.kind == GuiEvent::Kind::SelectionChanged && e.value >= 0 &&
            static_cast<size_t>(e.value) < bench_rows_.size()) {
            bench_selected_ = e.value;
            show_bench_results(*d);
        }
        return;
    }
    if (ascii_iequals(n, kCampaignSelect)) fill_campaign_select(*d);
    else if (ascii_iequals(n, kCustomStaging) && e.control == "IDC_STAGING_MAP_LIST") fill_custom_staging(*d);
    else if (ascii_iequals(n, kTutorial) && e.control == "IDC_STAGING_MAP_LIST") fill_tutorial_description(*d);
    else if (ascii_iequals(n, kSkirmish) && e.kind == GuiEvent::Kind::SelectionChanged) {
        if (e.control == "IDC_GAME_TYPE_LIST" && e.value >= 0 && static_cast<size_t>(e.value) < game_type_rows_.size()) {
            if (const int32_t t = game_type_rows_[static_cast<size_t>(e.value)]; t != game_type_) {
                game_type_ = t;
                skirmish_options_.win_condition = 0;  // skm1 t02 (legacy docs/re/UI.md 9.7, 0x4acf00 keep = 1): the type's default condition
                // [port] the pre-built base the Space type forced off is not carried to a land type
                if (t != kSkirmishGameSpace) skirmish_options_.prebuilt_base = p_.skirmish_option_defaults.prebuilt_base;
                fill_skirmish_maps(*d);
            }
        } else if (e.control == "IDC_STAGING_MAP_LIST") {
            // legacy docs/re/UI.md 9.7: every selection change stores the row's map for the current game type.
            if (e.value >= 0 && static_cast<size_t>(e.value) < map_view_.size())
                last_map_[game_type_ == kSkirmishGameSpace ? 1 : 0] = maps_[map_view_[static_cast<size_t>(e.value)]].map;
            fill_skirmish_preview(*d);
            fill_skirmish_slots(*d);  // ui1 t07
        } else if (ascii_istarts_with(e.control, "IDC_PLAYER_NAME_")) {
            fill_skirmish_slots(*d);  // an Open slot clears its row, an opened one fills it (0xfe7c0 [H])
            resolve_skirmish_colours(*d);
        } else if (ascii_istarts_with(e.control, "IDC_PLAYER_COLOR_") && e.control.size() == 18 && e.value >= 0 &&
                   static_cast<size_t>(e.value) < colour_palette_.size()) {
            // legacy docs/re/UI.md 9.7: the pick is stored as it is, then the clash rule runs in slot order.
            const int32_t slot = e.control.back() - '0';
            if (slot >= 0 && slot < skirmish_slots_) {
                slot_colour_[slot] = e.value;
                resolve_skirmish_colours(*d);
            }
        }
    }
    else if (ascii_iequals(n, kAdvanced) && e.kind == GuiEvent::Kind::ValueChanged) {  // ui1 t06
        options_changed_ = true;  // every slider event sets flag 0x20
        show_game_option_values(*d);
    }
    else if (ascii_iequals(n, kSkirmishAdvanced) && (e.kind == GuiEvent::Kind::ValueChanged || e.kind == GuiEvent::Kind::SelectionChanged ||
                                                    e.kind == GuiEvent::Kind::Checked))
        skirmish_options_rules(*d);  // skm1 t02
    else if (ascii_iequals(n, kAudio) && e.kind == GuiEvent::Kind::ValueChanged) {
        MenuAction a = act(MenuAction::Kind::PreviewAudio);
        a.audio = read_audio(*d);
        out.push_back(std::move(a));
    } else if (ascii_iequals(n, kAudio) && e.kind == GuiEvent::Kind::SliderReleased) {
        // #62 t01 (0x81c20, dialog event 5 [H]): the released SFX / dialog volume slider plays its test sound
        if (e.control == "IDC_SLIDER_SOUND_EFFECTS_VOLUME") out.push_back(act(MenuAction::Kind::TestAudioSfx));
        else if (e.control == "IDC_SLIDER_DIALOG_VOLUME") out.push_back(act(MenuAction::Kind::TestAudioSpeech));
    } else if ((ascii_iequals(n, kSave) || ascii_iequals(n, kLoad)) && e.control == "IDC_SAVE_GAME_LIST" &&
               e.kind == GuiEvent::Kind::RowClicked) {
        toggle_save_group(*d, e.value);  // [port: Gabriel] a group row opens / closes
    } else if (ascii_iequals(n, kSave) && e.control == "IDC_SAVE_GAME_LIST" && e.kind == GuiEvent::Kind::SelectionChanged) {
        // N1 / t09: the save's name (the file), not its label.
        if (const int32_t si = row_save(e.value); si >= 0 && !save_blocked_)
            d->set_text("IDC_SAVE_GAME_NAME_EDIT", utf8_to_utf32(saves_[static_cast<size_t>(si)].name));
    } else if (ascii_iequals(n, kLoad) && e.kind == GuiEvent::Kind::DoubleClicked && e.control == "IDC_SAVE_GAME_LIST") {
        if (const int32_t si = row_save(e.value); si >= 0) {
            MenuAction a = act(MenuAction::Kind::LoadGame);
            a.save = saves_[static_cast<size_t>(si)].name;
            out.push_back(std::move(a));
        }
    } else if (is_port_controls(n) && e.kind == GuiEvent::Kind::ValueChanged) {  // [port: Gabriel] FOV value labels
        if (e.control == "IDC_PORT_GALACTIC_FOV_SLIDER") d->set_text("IDC_PORT_GALACTIC_FOV_VALUE", fov_text(static_cast<float>(e.value)));
        if (e.control == "IDC_PORT_TACTICAL_FOV_SLIDER") d->set_text("IDC_PORT_TACTICAL_FOV_VALUE", fov_text(static_cast<float>(e.value)));
    } else if (is_port_controls(n) && e.kind == GuiEvent::Kind::SelectionChanged && e.control == "IDC_PORT_CAMERA_MODE") {
        d->enable("IDC_PORT_CHORD_ORBIT", e.value == 1);
    } else if (ascii_iequals(n, kVideo) && e.kind == GuiEvent::Kind::ValueChanged) {  // [port] the value beside the Gamma slider (U8)
        if (e.control == "IDC_GAMMA_SLIDER") d->set_text("IDC_PORT_GAMMA_VALUE", value_text(e.value));
        if (e.control == "IDC_PORT_FRAME_CAP_SLIDER") {  // [port: Gabriel] the custom cap: moving the slider picks Custom
            d->set_text("IDC_PORT_FRAME_CAP_VALUE", fps_text(*gui_, e.value));
            d->set_selected("IDC_PORT_FRAME_CAP", kFrameCapRowCustom);
        }
    } else if (ascii_iequals(n, kAdvancedVideo) && e.kind == GuiEvent::Kind::SelectionChanged) {
        // [port: Gabriel] Graphics: a quality level picked in Detail Level sets the seven lists to its preset at once (Custom
        // leaves them); a change in one of the seven moves Detail Level to the level they now make (a mix is Custom).
        if (e.control == "IDC_PORT_DETAIL_LEVEL") {
            if (e.value >= 0 && static_cast<size_t>(e.value) < kQualityCount) {
                AdvancedVideoSettings s = read_advanced_video(*d);
                set_advanced_detail(s, kQualityPresets[static_cast<size_t>(e.value)]);
                for (const AdvLevel& l : kAdvLevels) d->set_selected(l.combo, static_cast<int32_t>(level_index(l.choices, s.*l.field)));
            }
        } else if (std::any_of(std::begin(kAdvLevels), std::end(kAdvLevels), [&](const AdvLevel& l) { return e.control == l.combo; })) {
            d->set_selected("IDC_PORT_DETAIL_LEVEL", static_cast<int32_t>(quality_level(read_advanced_video(*d))));
        } else if (e.control == "IDC_PORT_UPSCALER") {
            enable_upscale_rows(*gui_, *d);
        }
    } else if (keyboard_page(n) >= 0 && e.kind == GuiEvent::Kind::Checked && ascii_istarts_with(e.control, "IDC_KEYBOARD_OPTIONS_")) {
        const int32_t page = e.control.back() - '1';
        if (page >= 0 && page < 5 && !ascii_iequals(n, kKeyboardPages[page])) go(kKeyboardPages[page]);
    }
}

void FrontEnd::on_click(const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog, c = e.control;
    GuiDialog* d = gui_->find(n);
    auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
    if (ascii_iequals(n, kMain)) {
        if (is("IDC_MAIN_MENU_TUTORIAL")) go(kTutorial);
        else if (is("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES") || is("IDC_MAIN_MENU_PLAY_DEMO")) go(kSingle);
        else if (is("IDC_LOAD_GAME_MAIN")) push(kLoad);
        else if (is("IDC_OPTIONS")) go(kOptions);
        else if (is("IDC_MENU_CREDITS")) out.push_back(act(MenuAction::Kind::ShowCredits));
        else if (is("IDC_MAIN_MENU_EXIT2")) {
            quit_action_ = "exit";
            push(kQuit);
        }
    } else if (ascii_iequals(n, kSingle)) {
        if (is("IDC_NEW_CAMPAIGN_BUTTON")) new_campaign(out);
        else if (is("IDC_CUSTOM_CAMPAIGN_BUTTON")) go(kCustomStaging);
        else if (is("IDC_SKIRMISH_GAMES_BUTTON")) go(kSkirmish);
        else if (is("IDC_BACK_BUTTON_MAIN")) go(kMain);
        else if (is("IDC_MENU_CREDITS")) out.push_back(act(MenuAction::Kind::ShowCredits));
    } else if (ascii_iequals(n, kCampaignSelect) && d) {
        if (is("IDC_CANCEL_BUTTON")) go(kSingle);
        else if (is("IDC_PLAY_FACTION_A_BUTTON") || is("IDC_PLAY_FACTION_B_BUTTON")) {
            const GuiControl* list = d->get("IDC_CAMPAIGNS_LIST");
            const size_t fi = is("IDC_PLAY_FACTION_A_BUTTON") ? 0 : 1;
            if (list && list->selected >= 0 && static_cast<size_t>(list->selected) < menu_.story.size()) {
                const CampaignSetInfo& s = menu_.story[static_cast<size_t>(list->selected)];
                if (fi < s.factions.size()) {
                    MenuAction a = act(MenuAction::Kind::StartCampaign);
                    a.campaign = s.factions[fi].campaign;
                    a.faction = s.factions[fi].faction;
                    a.difficulty = difficulty_of(*d);
                    out.push_back(std::move(a));
                }
            }
        }
    } else if (ascii_iequals(n, kMainCampaign) && d) {  // #452: the handler 0xc5250 [H]
        // EASY / MEDIUM / HARD are one radio group: the checked one is the difficulty (difficulty_of).
        if (is("IDC_CANCEL_BUTTON")) go(kSingle);
        else if (is("IDC_MAIN_CAMPAIGN_START") || is("IDC_PLAY_FACTION_A_BUTTON_BIG")) {
            const CampaignChoice* choice = main_campaign();
            if (choice && !main_campaign_started_) {  // one start: IDC_PLAY_FACTION_A_BUTTON_BIG stays shown
                main_campaign_started_ = true;
                d->show("IDC_CANCEL_BUTTON", false);  // while it loads: Back and Start hidden, the progress bar shown
                d->show("IDC_MAIN_CAMPAIGN_START", false);
                d->show("IDC_LOAD_FACTION_A_PROGRESS", true);
                MenuAction a = act(MenuAction::Kind::StartCampaign);
                a.campaign = choice->campaign;
                a.faction = choice->faction;
                a.difficulty = difficulty_of(*d);
                out.push_back(std::move(a));
            }
        }
    } else if (ascii_iequals(n, kCustomStaging) && d) {
        if (is("IDC_CANCEL_BUTTON")) go(kSingle);
        else if (is("IDC_SELECT_OPTIONS")) {
            // the tech slider range of the selected campaign and faction (MCX5_RE_ANSWERS Q3.1).
            tech_range_ = TechSliderRange{};
            const GuiControl* list = d->get("IDC_STAGING_MAP_LIST");
            const GuiControl* fc = d->get("IDC_FACTION_COMBO");
            if (list && list->selected >= 0 && static_cast<size_t>(list->selected) < menu_.custom.size()) {
                const CampaignSetInfo& s = menu_.custom[static_cast<size_t>(list->selected)];
                const size_t fi = fc && fc->selected >= 0 ? static_cast<size_t>(fc->selected) : 0;
                if (fi < s.factions.size())
                    tech_range_ = tech_slider_range(s.factions[fi], p_.tech_adjustment ? p_.tech_adjustment(s.factions[fi].faction) : 0);
            }
            push(kAdvanced);
        } else if (is("IDC_PLAY_BUTTON")) {
            const GuiControl* list = d->get("IDC_STAGING_MAP_LIST");
            const GuiControl* fc = d->get("IDC_FACTION_COMBO");
            if (list && list->selected >= 0 && static_cast<size_t>(list->selected) < menu_.custom.size()) {
                const CampaignSetInfo& s = menu_.custom[static_cast<size_t>(list->selected)];
                const size_t fi = fc && fc->selected >= 0 ? static_cast<size_t>(fc->selected) : 0;
                if (fi < s.factions.size()) {
                    MenuAction a = act(MenuAction::Kind::StartCampaign);
                    a.campaign = s.factions[fi].campaign;
                    a.faction = s.factions[fi].faction;
                    a.difficulty = difficulty_of(*d);
                    a.game_options = game_options_;  // the advanced options (set = false: the campaign's)
                    game_options_.set = false;       // retail clears flag 0x20 after the campaign start's copy
                    out.push_back(std::move(a));
                }
            }
        }
    } else if (ascii_iequals(n, kAdvanced) && d) {  // ui1 t06
        if (is("IDC_BUTTON_ACCEPT")) {
            game_options_ = read_game_options(*d);
            game_options_stored_ = true;
            pop();
        } else if (is("IDC_CANCEL_BUTTON")) {
            pop();
        } else if (is("IDC_DEFAULTS_BUTTON")) {
            fill_game_options(*d, p_.game_option_defaults);
            options_changed_ = false;  // Defaults clears flag 0x20
        } else if (is("IDC_ALLOW_RANDOM_EVENTS")) {
            options_changed_ = true;  // a checkbox event sets flag 0x20 (the box is greyed in FoC)
        }
    } else if (ascii_iequals(n, kSkirmishAdvanced) && d) {  // skm1 t02
        if (is("IDC_BUTTON_ACCEPT")) {
            skirmish_options_ = read_skirmish_options(*d);
            pop();
        } else if (is("IDC_CANCEL_BUTTON")) {
            pop();
        } else if (is("IDC_DEFAULTS_BUTTON")) {
            fill_skirmish_options(*d, p_.skirmish_option_defaults);
        } else if (is("IDC_ALLOW_HEROES") || is("IDC_ALLOW_STARTING_UNIT_PURCHASE") || is("IDC_ALLOW_SUPER_WEAPONS") ||
                   is("IDC_PRE_BUILT_BASE")) {
            skirmish_options_rules(*d);
        }
    } else if (ascii_iequals(n, kSkirmish) && d) {
        if (is("IDC_CANCEL_BUTTON")) go(kSingle);
        else if (is("IDC_SELECT_OPTIONS")) push(kSkirmishAdvanced);  // retail 0xea8d0 picks the skirmish dialog
        else if (is("IDC_SELECT_OFFICIAL_MAPS") || is("IDC_SELECT_CUSTOM_MAPS")) {
            custom_tab_ = is("IDC_SELECT_CUSTOM_MAPS");
            fill_skirmish_maps(*d);
        } else if (is("IDC_SKIRMISH_START_GAME_BUTTON")) {
            const GuiControl* list = d->get("IDC_STAGING_MAP_LIST");
            if (list && list->selected >= 0 && static_cast<size_t>(list->selected) < map_view_.size()) {
                MenuAction a = act(MenuAction::Kind::StartSkirmish);
                a.map = maps_[map_view_[static_cast<size_t>(list->selected)]].map;
                a.game_type = game_type_;
                a.skirmish_options = skirmish_options_;  // skm1 t02 (set = false: the host's defaults)
                for (int32_t p = 0; p < skirmish_slots_; ++p) {
                    char id[32];
                    std::snprintf(id, sizeof id, "IDC_PLAYER_NAME_%d", p);
                    const GuiControl* nm = d->get(id);
                    if (p >= 2 && (!nm || nm->selected < 1)) continue;  // Open (no player)
                    // the slot's AI difficulty (slot 1: rows Easy / Medium / Hard; slots 2..: Open first)
                    const int32_t row = nm && nm->selected >= 0 ? nm->selected : (p >= 2 ? 2 : 1);
                    a.difficulties.push_back(p == 0 ? 1 : std::clamp(p >= 2 ? row - 1 : row, 0, 2));
                    if (p == 1) a.difficulty = a.difficulties.back();
                    a.colors.push_back(slot_colour_[p]);
                    std::snprintf(id, sizeof id, "IDC_PLAYER_FACTION_%d", p);
                    const GuiControl* f = d->get(id);
                    const size_t fi = f && f->selected >= 0 ? static_cast<size_t>(f->selected) : 0;
                    a.factions.push_back(fi < p_.skirmish_factions.size() ? p_.skirmish_factions[fi].name : std::string());
                    std::snprintf(id, sizeof id, "IDC_PLAYER_TEAM_%d", p);
                    const GuiControl* t = d->get(id);
                    a.teams.push_back((t && t->selected >= 0 ? t->selected : skirmish_default_team(p)) + 1);
                }
                out.push_back(std::move(a));
            }
        }
    } else if (ascii_iequals(n, kTutorial) && d) {
        if (is("IDC_CANCEL_BUTTON")) go(kMain);
        else if (is("IDC_PLAY_BUTTON")) {
            const GuiControl* list = d->get("IDC_STAGING_MAP_LIST");
            if (list && list->selected >= 0 && static_cast<size_t>(list->selected) < menu_.tutorials.size() &&
                !menu_.tutorials[static_cast<size_t>(list->selected)].factions.empty()) {
                const CampaignSetInfo& s = menu_.tutorials[static_cast<size_t>(list->selected)];
                MenuAction a = act(MenuAction::Kind::StartTutorial);
                a.campaign = s.factions.front().campaign;
                a.faction = s.factions.front().faction;
                out.push_back(std::move(a));
            }
        }
    } else if (ascii_iequals(n, kOptions) || ascii_iequals(n, kInGameOptions)) {
        if (is("IDC_MAIN_OPTIONS_AUDIO") || is("IDC_IN_GAME_OPTIONS_AUDIO")) push(kAudio);
        else if (is("IDC_MAIN_OPTIONS_VIDEO") || is("IDC_IN_GAME_OPTIONS_VIDEO")) push(kVideo);  // Display
        else if (is("IDC_PORT_MAIN_OPTIONS_GRAPHICS") || is("IDC_PORT_IN_GAME_OPTIONS_GRAPHICS")) push(kAdvancedVideo);  // [port: Gabriel]
        else if (is("IDC_MAIN_OPTIONS_GAMEPLAY") || is("IDC_IN_GAME_OPTIONS_GAMEPLAY")) push(kGameplay);
        else if (is("IDC_MAIN_OPTIONS_KEYBOARD") || is("IDC_IN_GAME_OPTIONS_KEYBOARD")) {
            keys_work_ = p_.hotkeys ? *p_.hotkeys : HotkeyTable{};
            keys_dirty_ = false;
            push(kKeyboardPages[0]);
        } else if (is("IDC_MAIN_OPTIONS_MODS") || is("IDC_MAIN_OPTIONS_NETWORK") || is("IDC_IN_GAME_OPTIONS_NETWORK")) {  // [port: Gabriel]
            keys_work_ = p_.hotkeys ? *p_.hotkeys : HotkeyTable{};
            keys_dirty_ = false;
            push(kPortControlsDialog);
        } else if (is("IDC_OK_MAIN")) go(kMain);
        else if (is("IDC_OK_IN_GAME")) pop();
        else if (is("IDC_MENU_CREDITS")) out.push_back(act(MenuAction::Kind::ShowCredits));
    } else if (ascii_iequals(n, kAudio) && d) {
        if (is("IDC_OK")) {
            MenuAction a = act(MenuAction::Kind::ApplyAudio);
            a.audio = read_audio(*d);
            out.push_back(std::move(a));
            out.push_back(act(MenuAction::Kind::StopAudioTest));  // #62 t01: 0x81c20 IDC_OK -> 0x81bd0
            pop();
        } else if (is("IDC_CANCEL")) {
            MenuAction a = act(MenuAction::Kind::PreviewAudio);
            a.audio = audio_before_;
            out.push_back(std::move(a));
            out.push_back(act(MenuAction::Kind::StopAudioTest));  // #62 t01: 0x81c20 IDC_CANCEL -> 0x81bd0
            pop();
        } else if (is("IDC_RESTORE_DEFAULT")) {
            fill_audio(*d, AudioVolumes{});
            MenuAction a = act(MenuAction::Kind::PreviewAudio);
            a.audio = read_audio(*d);
            out.push_back(std::move(a));
        }
    } else if (ascii_iequals(n, kVideo) && d) {
        if (is("IDC_OK") || is("IDC_APPLY")) {
            MenuAction a = act(MenuAction::Kind::ApplyVideo);
            VideoSettings v = p_.video ? p_.video() : VideoSettings{};
            const int32_t previous_resolution = v.resolution;  // the mode in use now (provider)
            if (const GuiControl* l = d->get("IDC_RESOLUTION_LIST")) v.resolution = l->selected;
            auto val = [&](const char* id, int32_t& o) {
                if (const GuiControl* x = d->get(id)) o = x->value;
            };
            // Anti-aliasing and the detail level are set in Graphics ([port: Gabriel] Display / Graphics split): kept as they are.
            if (const GuiControl* x = d->get("IDC_PORT_WINDOW_MODE"); x && x->selected >= 0 && static_cast<size_t>(x->selected) < kWindowModeCount)
                v.window_mode = static_cast<WindowMode>(x->selected);
            // A list left on the row the stored value shows keeps that value (a hand-edited profile's 130 stays 130).
            if (const std::optional<size_t> row = picked(*d, "IDC_PORT_UI_SCALE", std::size(kUiScaleChoices)); row && *row != ui_scale_row(v.ui_scale))
                v.ui_scale = kUiScaleChoices[*row];
            if (const GuiControl* x = d->get("IDC_WIDESCREEN")) v.widescreen = x->checked;
            // U9: the V-Sync Mode list is the one v-sync setting: row 0 is Off (the mode is remembered while v-sync is off).
            if (const GuiControl* x = d->get("IDC_PORT_VSYNC_MODE"); x && x->selected >= 0 && static_cast<size_t>(x->selected) <= kVsyncModeCount) {
                v.vsync = x->selected > 0;
                if (v.vsync) v.vsync_mode = static_cast<VsyncMode>(x->selected - 1);
            }
            if (const GuiControl* x = d->get("IDC_PORT_FRAME_CAP"); x && x->selected == kFrameCapRowOff) v.frame_cap = 0;
            else if (x && x->selected == kFrameCapRowDisplay) v.frame_cap = kFrameCapDisplay;
            else if (const GuiControl* sl = d->get("IDC_PORT_FRAME_CAP_SLIDER"); x && x->selected == kFrameCapRowCustom && sl)
                v.frame_cap = sl->value;
            val("IDC_GAMMA_SLIDER", v.gamma);
            // t12: a different resolution / refresh rate asks "keep these settings?" first (the Yes answer stores it).
            const bool confirm = v.resolution >= 0 && v.resolution != previous_resolution && !res_confirm_;
            if (confirm) {
                if (is("IDC_OK")) pop();
                begin_resolution_confirm(v, previous_resolution, out);
                return;
            }
            a.video = std::move(v);
            out.push_back(std::move(a));
            if (is("IDC_OK")) pop();
        } else if (is("IDC_CANCEL")) {
            pop();
        }
    } else if (ascii_iequals(n, kAdvancedVideo) && d) {
        if (is("IDC_OK") || is("IDC_APPLY")) {
            // [port: Gabriel] Graphics: the Anti-Aliasing, Upscaler and Upscaler Quality lists, when one moved off the stored
            // value's row, store their rows' values (an ApplyVideo with the display settings in force, so nothing else
            // changes); left alone, nothing is sent for them.
            const VideoSettings now = p_.video ? p_.video() : VideoSettings{};
            VideoSettings next = now;
            const auto take = [&](const char* id, std::span<const LevelChoice> choices, int32_t& field) {
                if (const std::optional<size_t> row = picked(*d, id, choices.size()); row && *row != level_index(choices, field))
                    field = choices[*row].value;
            };
            take("IDC_PORT_ANTI_ALIASING", kAntiAliasChoices, next.anti_alias);
            take("IDC_PORT_UPSCALER", kUpscalerChoices, next.upscaler);
            take("IDC_PORT_UPSCALE_QUALITY", kUpscaleQualityChoices, next.upscale_quality);
            if (next.anti_alias != now.anti_alias || next.upscaler != now.upscaler || next.upscale_quality != now.upscale_quality) {
                MenuAction v = act(MenuAction::Kind::ApplyVideo);
                v.video = std::move(next);
                out.push_back(std::move(v));
            }
            MenuAction a = act(MenuAction::Kind::ApplyAdvancedVideo);
            a.advanced = read_advanced_video(*d);
            d->set_selected("IDC_PORT_DETAIL_LEVEL", static_cast<int32_t>(quality_level(a.advanced)));
            out.push_back(std::move(a));
            if (is("IDC_OK")) pop();
        } else if (is("IDC_CANCEL")) {
            pop();
        }
    } else if (ascii_iequals(n, kGameplay) && d) {
        if (is("IDC_BUTTON_ACCEPT")) {
            MenuAction a = act(MenuAction::Kind::ApplyGameplay);
            a.gameplay = read_gameplay(*d);
            out.push_back(std::move(a));
            pop();
        } else if (is("IDC_CANCEL_BUTTON")) {
            pop();
        } else if (is("IDC_DEFAULTS_BUTTON")) {
            fill_gameplay(*d, GameplaySettings{});
        }
    } else if (keyboard_page(n) >= 0 && d) {
        if (is("IDC_APPLY")) {
            apply_keys(out);
            pop();
        } else if (is("IDC_OK")) {  // Back: UI5 t09 (legacy docs/re/UI.md §4.3) closes, nothing applied, no question; the edits are
            keys_dirty_ = false;     // dropped (the next open copies the applied table)
            pop();
        } else if (is("IDC_RESTORE_DEFAULTS")) {
            keys_work_.reset_defaults();
            keys_dirty_ = true;
            fill_keyboard(*d);
        }
    } else if (ascii_iequals(n, kPortModsDialog) && d) {  // modc t08
        const GuiControl* launch = d->get("IDC_PORT_MODS_LAUNCH");
        if (is("IDC_CANCEL_BUTTON")) {
            go(kMain);
        } else if (is("IDC_PORT_MODS_LAUNCH") && launch && launch->enabled) {
            MenuAction a = act(MenuAction::Kind::LaunchMod);
            a.mod = mod_selected_;
            out.push_back(std::move(a));
        }
    } else if (ascii_iequals(n, kPortBenchDialog) && d) {  // #160
        const GuiControl* run = d->get("IDC_PORT_BENCH_RUN");
        if (is("IDC_CANCEL_BUTTON")) {
            go(kMain);
        } else if (is("IDC_PORT_BENCH_RUN") && run && run->enabled && bench_selected_ >= 0 &&
                   static_cast<size_t>(bench_selected_) < bench_rows_.size()) {
            MenuAction a = act(MenuAction::Kind::RunBenchmark);
            a.bench = bench_rows_[static_cast<size_t>(bench_selected_)].id;
            out.push_back(std::move(a));
        }
    } else if (is_port_controls(n) && d) {  // [port: Gabriel]
        if (is("IDC_BUTTON_ACCEPT")) {
            MenuAction a = act(MenuAction::Kind::ApplyCamera);
            a.camera = read_port_controls(*d);
            if (p_.hotkeys) *p_.hotkeys = keys_work_;
            if (p_.hotkeys && p_.bindings) p_.hotkeys->apply_to_bindings(*p_.bindings, a.camera.tactical_camera_mode);
            if (p_.bindings) p_.bindings->set_queue_mods(a.camera.queue_mods);
            keys_dirty_ = false;
            out.push_back(std::move(a));
            out.push_back(act(MenuAction::Kind::KeybindingsChanged));
            pop();
        } else if (is("IDC_CANCEL_BUTTON")) {
            pop();
        } else if (is("IDC_DEFAULTS_BUTTON")) {
            const HotkeyTable defaults;
            for (const EditSlot& es : kEditSlots) {
                if (!ascii_istarts_with(es.edit, "IDC_EDIT_PORT_")) continue;
                const int32_t slot = hotkey_slot(es.slot);
                if (slot >= 0) keys_work_.bind(static_cast<uint16_t>(slot), defaults.binding(static_cast<uint16_t>(slot)));
            }
            keys_dirty_ = true;
            fill_port_controls(*d, CameraSettings{});
        }
    } else if (ascii_iequals(n, kPause)) {
        if (is("IDC_SAVE_GAME")) push(kSave);
        else if (is("IDC_LOAD_GAME")) push(kLoad);
        else if (is("IDC_INGAME_OPTIONS")) push(kInGameOptions);
        else if (is("IDC_GAME_OPTIONS_QUIT")) {
            // #1095 (retail capture [M]): the Esc menu goes away while "Quit Current Game?" is up; No / Esc bring it back.
            quit_action_ = "main";
            go(kQuit);
        } else if (is("IDC_GAME_OPTIONS_RESUME")) {
            close_pause_menu();
            out.push_back(act(MenuAction::Kind::ResumeGame));
        }
    } else if (ascii_iequals(n, kSave) && d) {
        if (is("IDC_SAVE_CANCEL_BUTTON")) pop();
        else if (is("IDC_SAVE_GAME_BUTTON") && !save_blocked_) {
            const GuiControl* ed = d->get("IDC_SAVE_GAME_NAME_EDIT");
            // t13: the typed name goes out as UTF-8 (sanitize_save_name keeps valid UTF-8), so a selected non-ASCII
            // save is overwritten, not copied under an underscored name.
            const std::string name = ed ? utf32_to_utf8(ed->text) : std::string{};
            if (!name.empty() && p_.save_exists && p_.save_exists(name)) {  // N1 / t09: overwrite? (Yes = SaveGame)
                confirm_save_ = name;
                quit_action_ = "overwrite";
                push(kQuit);
            } else if (!name.empty()) {
                MenuAction a = act(MenuAction::Kind::SaveGame);
                a.save = name;
                out.push_back(std::move(a));
                pop();
            }
        } else if (is("IDC_DELETE_GAME_BUTTON")) {
            if (const int32_t si = selected_save(*d); si >= 0) {  // N1 / t09: confirm first
                confirm_save_ = saves_[static_cast<size_t>(si)].name;
                quit_action_ = "delete";
                push(kQuit);
            }
        }
    } else if (ascii_iequals(n, kLoad) && d) {
        if (is("IDC_LOAD_CANCEL_BUTTON")) pop();
        else if (is("IDC_LOAD_GAME_BUTTON") || is("IDC_DELETE_GAME_BUTTON")) {
            const GuiControl* l = d->get("IDC_SAVE_GAME_LIST");
            if (l && is("IDC_LOAD_GAME_BUTTON") && toggle_save_group(*d, l->selected)) {
                // [port: Gabriel] Load on a group row opens / closes it
            } else if (const int32_t si = selected_save(*d); si >= 0) {
                const std::string& name = saves_[static_cast<size_t>(si)].name;
                if (is("IDC_DELETE_GAME_BUTTON")) {  // N1 / t09: confirm first
                    confirm_save_ = name;
                    quit_action_ = "delete";
                    push(kQuit);
                } else {
                    MenuAction a = act(MenuAction::Kind::LoadGame);
                    a.save = name;
                    out.push_back(std::move(a));
                }
            }
        }
    } else if (ascii_iequals(n, kResConfirm) && res_confirm_) {
        if (is("IDC_DIALOG_BOX_BUTTON_LEFT")) end_resolution_confirm(true, out);
        else if (is("IDC_DIALOG_BOX_BUTTON_RIGHT")) end_resolution_confirm(false, out);
    } else if (ascii_iequals(n, kQuit) || (ascii_iequals(n, kSuggestBox) && quit_action_ == "suggest_tutorial")) {
        if (is("IDC_DIALOG_BOX_BUTTON_LEFT") && quit_action_ == "rebind") {  // OK: the key moves here
            pop();
            if (rebind_slot_ >= 0) {
                keys_work_.bind(static_cast<uint16_t>(rebind_slot_), rebind_key_);
                keys_dirty_ = true;
                refill_keys();
            }
            quit_action_.clear();
            rebind_slot_ = rebind_other_ = -1;
        } else if (is("IDC_DIALOG_BOX_BUTTON_RIGHT") && quit_action_ == "rebind") {  // Cancel: nothing changes
            pop();
            quit_action_.clear();
            rebind_slot_ = rebind_other_ = -1;
        } else if ((is("IDC_DIALOG_BOX_BUTTON_LEFT") || is("IDC_DIALOG_BOX_BUTTON_RIGHT")) && quit_action_ == "suggest_tutorial") {
            const bool yes = is("IDC_DIALOG_BOX_BUTTON_LEFT");  // #452: Yes the tutorial list, No the campaign dialog
            pop();
            quit_action_.clear();
            go(yes ? kTutorial : kMainCampaign);
        } else if (is("IDC_DIALOG_BOX_BUTTON_LEFT")) {
            pop();
            if (quit_action_ == "overwrite" || quit_action_ == "delete") {  // N1 / t09: the confirmed save request
                MenuAction a = act(quit_action_ == "overwrite" ? MenuAction::Kind::SaveGame : MenuAction::Kind::DeleteSave);
                a.save = confirm_save_;
                out.push_back(std::move(a));
                if (quit_action_ == "overwrite" && ascii_iequals(top(), kSave)) pop();  // saved: the Save dialog closes
                quit_action_.clear();
            } else {
                out.push_back(act(quit_action_ == "exit" ? MenuAction::Kind::ExitGame : MenuAction::Kind::QuitToMainMenu));
                if (quit_action_ == "main") quit_action_.clear();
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
    if (quit_action_ != "main") return;
    quit_action_.clear();
    if (in_game_ && !gui_->find(kPause)) push(kPause);
}

void FrontEnd::apply_keys(std::vector<MenuAction>& out) {
    if (p_.hotkeys) *p_.hotkeys = keys_work_;
    if (p_.hotkeys && p_.bindings)
        p_.hotkeys->apply_to_bindings(*p_.bindings, p_.camera_settings ? p_.camera_settings().tactical_camera_mode
                                                                       : TacticalCameraMode::CurrentControls);
    keys_dirty_ = false;
    out.push_back(act(MenuAction::Kind::KeybindingsChanged));
}

// UI5 t08 (legacy docs/re/UI.md §4.5 "Hint list"): "Hint_<control id>" from the game text, wrapped into IDC_HINT_LIST's rows (white); a
// control without a hint shows one blank row. The list is shown from the first hover on.
void FrontEnd::show_hint(GuiDialog& d, std::string_view control) {
    if (!d.get("IDC_HINT_LIST")) return;
    const std::string key = "Hint_" + std::string(control);
    const TextDatabase* db = gui_->text_db();
    std::u32string hint = db && db->find(key) ? gui_->caption_text(key) : std::u32string(U" ");
    gui_->set_paragraphs(d, "IDC_HINT_LIST", {std::move(hint)}, Rgba8{255, 255, 255, 255});
    d.show("IDC_HINT_LIST", true);
}

void FrontEnd::refill_keys() {
    if (GuiDialog* d = gui_->top(); d && (keyboard_page(d->name()) >= 0 || is_port_controls(d->name()))) fill_keyboard(*d);
}

void FrontEnd::update(std::span<const GuiEvent> events, const InputFrame& raw, std::vector<MenuAction>& out) {
    if (!gui_) return;
    now_ = raw.time;
    if (video_status_stale_) {  // U9: last frame's Apply has reached the swapchain; the line says what is in use now
        video_status_stale_ = false;
        if (GuiDialog* vd = gui_->find(kVideo); vd && p_.video) vd->set_text("IDC_PORT_DISPLAY_INFO", gui_->port_text(p_.video().display_info));
    }
    if (res_confirm_) {  // t12: the countdown runs on the host's wall clock; a vanished dialog or the deadline reverts
        GuiDialog* cd = gui_->find(kResConfirm);
        if (!cd || now_ >= res_deadline_) end_resolution_confirm(false, out);
        else show_confirm_countdown(*cd);
    }
    // Key capture: a focused IDC_EDIT_* of a keyboard dialog takes the next key (Tab / Esc / modifiers excluded).
    if (GuiDialog* d = gui_->top(); d && (keyboard_page(d->name()) >= 0 || is_port_controls(d->name())) && d->focus_index() >= 0) {
        GuiControl& c = (*d)[static_cast<size_t>(d->focus_index())];
        const int32_t slot = c.type == GuiGadgetType::EditBox ? keyboard_edit_slot(c.id()) : -1;
        if (slot >= 0) {
            auto capture_key = [&](uint32_t k) {
                HotkeyBinding b;
                b.key = static_cast<int32_t>(k);
                b.mod = raw.keys_down.test(vk::kControl) ? HotkeyMod::Ctrl
                        : raw.keys_down.test(vk::kAlt)   ? HotkeyMod::Alt
                        : raw.keys_down.test(vk::kShift) ? HotkeyMod::Shift
                                                         : HotkeyMod::None;
                // [port] the port's own controls dialog (no retail counterpart) keeps a way to unbind its keys.
                if (is_port_controls(d->name()) && (k == vk::kBack || k == vk::kDelete) && b.mod == HotkeyMod::None) b = HotkeyBinding{};
                if (const std::vector<uint16_t> cf = keys_work_.conflicts(static_cast<uint16_t>(slot), b); !cf.empty()) {
                    rebind_slot_ = slot;  // TEXT_KEYBIND_WARNING_0 / _1: OK takes the key from the other action
                    rebind_other_ = cf.front();
                    rebind_key_ = b;
                    quit_action_ = "rebind";
                    push(kQuit);
                    return;
                }
                keys_work_.bind(static_cast<uint16_t>(slot), b);
                keys_dirty_ = true;
                fill_keyboard(*d);
            };
            bool captured = false;
            const bool wheel_slot = slot == static_cast<int32_t>(hk::kGalacticMapZoomIn) ||
                                    slot == static_cast<int32_t>(hk::kGalacticMapZoomOut);
            if (is_port_controls(d->name()) && wheel_slot && raw.wheel != 0.0f) {
                capture_key(raw.wheel > 0.0f ? vk::kWheelUp : vk::kWheelDown);
                captured = true;
            }
            for (uint32_t k = 1; !captured && k < 256; ++k) {
                // UI5 t09 (legacy docs/re/UI.md §4.3 Capture): every key but Shift / Ctrl / Alt alone binds, Delete and Backspace
                // included (retail has no per-slot clear); Esc is the dialog's cancel event. [port] Tab is a key here
                // (MissionHolocron's default; whether retail's field receives Tab is not settled).
                if (!raw.keys_pressed.test(k) || k == vk::kEscape || k == vk::kShift || k == vk::kControl || k == vk::kAlt ||
                    (k >= 0xA0 && k <= 0xA5))
                    continue;
                capture_key(k);
                break;
            }
        }
    }
    for (const GuiEvent& e : events) {
        switch (e.kind) {
            case GuiEvent::Kind::Clicked: on_click(e, out); break;
            case GuiEvent::Kind::Cancel: on_cancel(e, out); break;
            case GuiEvent::Kind::Checked:
            case GuiEvent::Kind::SelectionChanged:
            case GuiEvent::Kind::DoubleClicked:
            case GuiEvent::Kind::ValueChanged: on_change(e, out); break;
            case GuiEvent::Kind::SliderReleased:  // #62 t01: only the audio dialog's test sounds read it
                if (ascii_iequals(e.dialog, kAudio)) on_change(e, out);
                break;
            case GuiEvent::Kind::RowClicked:  // [port: Gabriel] only the saved games tree uses row clicks
                if (ascii_iequals(e.dialog, kSave) || ascii_iequals(e.dialog, kLoad)) on_change(e, out);
                break;
            case GuiEvent::Kind::Hovered:  // the single-player menu's hint list
                if (ascii_iequals(e.dialog, kSingle))
                    if (GuiDialog* d = gui_->find(kSingle)) show_hint(*d, e.control);
                break;
            case GuiEvent::Kind::Submitted:
                if (ascii_iequals(e.dialog, kSave)) {
                    GuiEvent b = e;
                    b.kind = GuiEvent::Kind::Clicked;
                    b.control = "IDC_SAVE_GAME_BUTTON";
                    on_click(b, out);
                }
                break;
            default: break;
        }
    }
    for (const MenuAction& a : out)
        if (a.kind == MenuAction::Kind::ApplyVideo) video_status_stale_ = true;
}

}  // namespace alamo::ui
