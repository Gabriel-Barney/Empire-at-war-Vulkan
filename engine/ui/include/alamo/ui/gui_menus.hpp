// P4 menus (legacy docs/re/UI.md §3.2 "Screens by dialog"): the front end and the in-game menu as a flow over the GUI
// dialogs, emitting MenuActions for the host (start / load / save / quit, settings). Nothing here touches the sim or
// the save format (N1): save / load are requests.
//
//   IDD_MAIN_MENU_DIALOG            Tutorial -> IDD_SELECT_TUTORIAL_DIALOG, Single Player -> IDD_SINGLE_PLAYER_GAMES_MENU_
//                                   DIALOG, Multiplayer hidden (out of scope; the column closes up), Load Game ->
//                                   IDD_LOAD_GAME_DIALOG, Options ->
//                                   IDD_MAIN_OPTIONS_DIALOG, Exit -> IDD_DIALOG_BOX_QUIT_CONFIRM -> ExitGame, Credits
//   IDD_SINGLE_PLAYER_GAMES_MENU_   New Campaign -> IDD_CAMPAIGN_SELECTION_DIALOG (story sets, faction A / B, difficulty
//   DIALOG                          slider), Custom Campaign -> IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG (custom sets, faction
//                                   combo, difficulty radios, advanced options), Skirmish -> IDD_SKIRMISH_STAGING_DIALOG
//   IDD_MAIN_OPTIONS_DIALOG /       Audio (IDD_AUDIO_OPTIONS_DIALOG: 4 sliders = AudioBus Master / Sfx / Speech / Music),
//   IDD_IN_GAME_OPTIONS_DIALOG      Display (the Video button: IDD_VIDEO_OPTIONS_DIALOG -> ApplyVideo), Graphics ([port:
//                                   Gabriel] button: IDD_ADVANCED_VIDEO_OPTIONS_DIALOG -> ApplyAdvancedVideo, plus ApplyVideo
//                                   when its Anti-Aliasing list changed; the shipped Auto Detect button is hidden), Keyboard (IDD_KEYBOARD_OPTIONS_DIALOG[_2.._5]:
//                                   key-capture edits bound to the P2 HotkeyTable, Accept syncs P1 Bindings), Gameplay
//                                   (IDD_GAMEPLAY_OPTIONS_DIALOG)
//   IDD_GAME_OPTIONS_DIALOG (pause) Save -> IDD_SAVE_GAME_DIALOG, Load -> IDD_LOAD_GAME_DIALOG, Options ->
//                                   IDD_IN_GAME_OPTIONS_DIALOG, Quit -> "Quit Current Game?" in place of the menu
//                                   (#1095; No / Esc bring the menu back) -> QuitToMainMenu, Resume / Esc
//   IDD_SAVE_GAME_DIALOG /          N1 / t09: the list shows SaveGameInfo::label (provider order); selecting a row puts
//   IDD_LOAD_GAME_DIALOG            its name in the save edit; Save on an existing name (save_exists) and Delete ask on
//                                   IDD_DIALOG_BOX_QUIT_CONFIRM (TEXT_SAVE_CONFIRM / TEXT_DELETE_CONFIRM, the save name
//                                   on IDC_USER_TEXT_STRING_1) before SaveGame / DeleteSave; a save_blocker reason
//                                   disables Save and the edit and shows the reason in it. The host re-lists with
//                                   refresh_saves() after deleting.
//                                   [port: Gabriel 2026-11-13] the list is a tree: SaveGameInfo::groups nests each save in
//                                   groups (rows "[+] label  (count)", indented one row height per level, the group's icon);
//                                   a mouse click on a group row (Load on a selected one) opens / closes it, the newest
//                                   save's groups open each time the dialog fills. Save rows show SaveGameInfo::icon.
//
// [port] choices: campaign menu rules (build_campaign_menu); faction button A / B = the set's first two factions in data
// order (hidden when absent); difficulty 0 easy / 1 normal / 2 hard (slider 0..2, radios); IDC_MAIN_MENU_PLAY_DEMO
// (same rectangle as Single Player), IDC_DEBUG_LOAD_SKIRMISH_MAP_BUTTON, IDC_MAIN_OPTIONS_MODS, network options and
// custom-map buttons hidden; audio slider moves send PreviewAudio, Cancel reverts; skirmish = 2 players (local + AI);
// key names in the keyboard edits are English VK names with Shift+ / Ctrl+ / Alt+; the IDC_EDIT_* -> hotkey slot table
// is a port table (keyboard_edit_slot) - ability rows are matched by meaning, marked guesses; Tab and Esc are never
// captured; quit-confirm captions use TEXT_BUTTON_YES / TEXT_BUTTON_NO / TEXT_BUTTON_QUIT_GAME.
#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/ui/camera.hpp"
#include "alamo/ui/gui_dialog.hpp"
#include "alamo/ui/hotkeys.hpp"
#include "alamo/ui/input.hpp"

namespace alamo::data {
class GameDatabase;
struct CampaignDef;
}  // namespace alamo::data

namespace alamo::ui {

// ---- Campaign list from the data layer -------------------------------------------------------------------
struct CampaignChoice {
    std::string campaign;  // CampaignDef name (the one to start)
    std::string faction;   // Starting_Active_Player
    // mcx4 t19 (MCX5_RE_ANSWERS Q3.1 [H]): Min_ / Max_Custom_Tech_Level (campaign +0x22C / +0x230; ctor 1 / 5), the
    // advanced options' tech slider bounds before the faction's Displayed_Tech_Level_Adjustment shift.
    int32_t min_custom_tech = 1, max_custom_tech = 5;
};
struct CampaignSetInfo {
    std::string set;                 // Campaign_Set
    std::string text_id, description_text;
    int32_t sort_order = 0;
    bool custom = false;             // Supports_Custom_Settings
    std::vector<CampaignChoice> factions;  // data order
    // #1032: the set's planets on the GC setup map picture (galactic_map_dot of each PLANET location of the first
    // campaign's <Locations>); filled by build_campaign_menu(db) only.
    std::vector<Vec2f> map_dots;
};
// #1032 (the map preview 0xfacb0 and its planet pass 0x102c50 [H]): the Galactic Conquest setup dialog's IDC_IMAGE is
// Galactic_Back.tga for every campaign, with one dot per planet of the selected campaign: the g_radar_blip component's
// art (0x203: Icon_Texture_Name i_radar_galactic_planet.tga) in the Neutral faction's <Color> (0x33e340(faction, 0) ->
// +0xa8; FoC 100 100 100 255). The dot of Galactic_Position (x, y) is at ((x + 220) / 440, 1 - (y + 260) / 520) of the
// image's area inset by 5 % (GuiMarker::pos, y down), each fraction clamped to 0..1: one scale for every map.
inline constexpr std::string_view kGalacticMapImage = "Galactic_Back.tga";
inline constexpr std::string_view kGalacticMapDot = "i_radar_galactic_planet.tga";
inline constexpr Rgba8 kGalacticMapDotColor{100, 100, 100, 255};
Vec2f galactic_map_dot(float x, float y);
struct CampaignMenu {
    std::vector<CampaignSetInfo> story;      // Supports_Custom_Settings false (New Campaign) [port]
    std::vector<CampaignSetInfo> custom;     // every listed single-player set (Custom Campaign / galactic conquest staging)
    std::vector<CampaignSetInfo> tutorials;  // Campaign_Set "Tutorial*"
};
// Rules: campaigns without Starting_Active_Player or with Is_Multiplayer (multiplayer sets) are skipped; Campaign_Set
// starting with "Tutorial" -> tutorials [port]; else:
// - custom = every Is_Listed campaign set (#695: the staging dialog 0x943c0 fills IDC_STAGING_MAP_LIST through 0xfb950,
//   which takes 0x478f90(single player, listed only; one campaign per Campaign_Set) and skips Tutorial campaigns; neither
//   reads Supports_Custom_Settings [H]), so a mod whose conquests all say Supports_Custom_Settings False still lists them;
// - story = Supports_Custom_Settings false [port: retail starts its story campaigns by name from their own menus].
// Sets are ordered by Sort_Order then first appearance (GameDatabase::campaigns_by_sort_order), factions in data order.
CampaignMenu build_campaign_menu(const data::GameDatabase& db);
CampaignMenu build_campaign_menu(std::span<const data::CampaignDef* const> sorted);

// ---- Settings exchanged with the host --------------------------------------------------------------------
struct AudioVolumes {  // audio::AudioBus Master / Sfx / Speech / Music, 0..1
    float master = 1.0f, sfx = 1.0f, speech = 1.0f, music = 1.0f;
    bool subtitles = true;
    friend bool operator==(const AudioVolumes&, const AudioVolumes&) = default;
};
// [port: Gabriel] the swap mode used while v-sync is on. IDC_PORT_VSYNC_MODE lists Off (Immediate) first, then these
// (row = mode + 1); it is the one v-sync setting (U9; Gabriel 2026-11-13: the shipped IDC_VSYNC_ENABLED check is hidden).
// FIFO (waits for the display's refresh) or Mailbox (no tearing, the newest finished frame is shown: lower latency, the GPU never waits).
enum class VsyncMode : uint8_t { Fifo, Mailbox };
inline constexpr size_t kVsyncModeCount = 2;
// [port: Gabriel] VideoSettings::frame_cap: frames per second, 0 = no cap, kFrameCapDisplay = the monitor's refresh rate.
// The cap holds with v-sync on too (e.g. 60 fps on a 144 Hz display with FIFO, or Mailbox capped at the refresh rate).
// Gabriel 2026-11-13: the IDC_PORT_FRAME_CAP list is Off / Display refresh rate / Custom (kFrameCapRow*), and the slider
// under it (IDC_PORT_FRAME_CAP_SLIDER, kFrameCapCustomMin .. kFrameCapCustomMax fps in steps of 1, its value shown in
// IDC_PORT_FRAME_CAP_VALUE) sets the Custom cap; moving the slider picks Custom.
inline constexpr int32_t kFrameCapDisplay = -1;
inline constexpr int32_t kFrameCapRowOff = 0, kFrameCapRowDisplay = 1, kFrameCapRowCustom = 2;
inline constexpr int32_t kFrameCapCustomMin = 20, kFrameCapCustomMax = 500;
inline constexpr int32_t kFrameCapCustomDefault = 60;  // the slider's place while the cap is Off / Display refresh rate
// [port: Gabriel 2026-11-13] IDC_PORT_WINDOW_MODE rows (in this order), replacing the shipped "Run in window" check
// (IDC_WINDOWED_MODE, hidden): Fullscreen = the monitor takes the picked resolution, a frameless window covers it and
// takes exclusive Vulkan full screen when the driver offers it (alt-tab minimizes it); Borderless = a frameless window over the monitor at the desktop's own resolution
// (the picked resolution's refresh rate is still applied, its size is not); Windowed = a framed window of the picked size.
enum class WindowMode : uint8_t { Fullscreen, Borderless, Windowed };
inline constexpr size_t kWindowModeCount = 3;
// [port: Gabriel 2026-11-13] IDC_PORT_UI_SCALE rows: DPI-style UI scale in percent (HudCanvas::make). 100 % = the
// original's size on a 1440p screen (kUiScaleUnitPixels per canvas unit), the same physical size on every resolution; the UI never grows past the original's fit-the-screen-height size (a larger choice shows that).
// The game starts at 100 % whatever the Windows display scale is (the process is per-monitor DPI aware).
inline constexpr int32_t kUiScaleChoices[] = {100, 125, 150, 175, 200, 225, 250, 275, 300, 350, 400, 450, 500};
inline constexpr int32_t kUiScaleMin = 100, kUiScaleMax = 500;
// [port: Gabriel 2026-11-13] Anti-aliasing modes (VideoSettings::anti_alias; the list kAntiAliasChoices below).
inline constexpr int32_t kAaOff = 0, kAaSmaa = 1, kAaTaa = 2, kAaMsaa2 = 3, kAaMsaa4 = 4, kAaMsaa8 = 5;
// [port: Gabriel 2026-11-13] Upscaler types (VideoSettings::upscaler; the list kUpscalerChoices below) and the upscaler's
// quality levels (VideoSettings::upscale_quality, render::UpscaleQuality order; the list kUpscaleQualityChoices below).
inline constexpr int32_t kUpscalerOff = 0, kUpscalerFsr = 1, kUpscalerXess = 2;
inline constexpr int32_t kUpscaleNative = 0, kUpscaleQuality = 1, kUpscaleBalanced = 2, kUpscalePerformance = 3, kUpscaleUltra = 4;
struct VideoSettings {
    std::vector<std::u32string> resolutions;  // list items ("1920 x 1080")
    int32_t resolution = -1;
    WindowMode window_mode = WindowMode::Fullscreen;  // [port: Gabriel] IDC_PORT_WINDOW_MODE
    int32_t ui_scale = 100;                           // [port: Gabriel] IDC_PORT_UI_SCALE, one of kUiScaleChoices
    bool widescreen = true;                           // [port: Gabriel 2026-12-08] IDC_WIDESCREEN (default on, as base FoC): off = a 4:3 frame stretched to the window
    bool vsync = true;
    VsyncMode vsync_mode = VsyncMode::Fifo;  // [port: Gabriel] IDC_PORT_VSYNC_MODE
    bool mailbox_available = true;           // false: the Mailbox row says the driver lacks it (FIFO is used)
    int32_t frame_cap = 0;                   // [port: Gabriel] IDC_PORT_FRAME_CAP (+ slider): 0, kFrameCapDisplay or fps
    std::u32string display_info;             // [port: Gabriel] IDC_PORT_DISPLAY_INFO ("160 Hz, Mailbox"); empty = blank
    int32_t detail = 100, gamma = 50;  // 0..100: Detail is picked from a list (kQualityPresets), Gamma is a slider
    int32_t anti_alias = kAaOff;       // [port: Gabriel] the Anti-aliasing list's mode (kAntiAliasChoices: kAaOff .. kAaMsaa8)
    int32_t upscaler = kUpscalerOff;   // [port: Gabriel] the Upscaler list's type (kUpscalerChoices)
    int32_t upscale_quality = kUpscaleQuality;  // [port: Gabriel] the Upscaler Quality list's level (kUpscaleQualityChoices)
    // Set on the ApplyVideo where the player picked a quality level (Low .. Ultra) the options did not already have: `detail`
    // is then that level's value and the host sets the seven advanced detail options to it (detail_preset). Left false when
    // the list still says what the options say, or says Custom, so a hand-made mix is never overwritten by an Apply.
    bool detail_picked = false;
    // IDC_DEVICE_DESC_STATIC (top right): the display adapter's name; its RC caption TEXT_VIDEO_RESOLUTION is a
    // placeholder the original overwrites, so empty leaves the field blank [port].
    std::u32string device;
    // [port: Gabriel] t12 (playtest 3): true on the ApplyVideo that follows a resolution change while the "keep these
    // settings?" dialog is open - the host applies it but must not store the mode yet. The Keep answer sends the same
    // settings again with this false (the host saves); a Revert / timeout sends the previous resolution, also false.
    bool unconfirmed = false;
};
// [port: Gabriel] t12: seconds the resolution-change confirmation waits before it reverts (the original's countdown,
// TEXT_REVERTING_IN_X_SECONDS, is not in the recovered specs: 15 s as Windows' own display dialog [M] guess).
inline constexpr double kResolutionConfirmSeconds = 15.0;
// IDD_ADVANCED_VIDEO_OPTIONS_DIALOG (the Graphics page since the Display / Graphics split): 7 detail options + 3 checks.
// [port: Gabriel] plus the port's ambient occlusion check (IDC_PORT_AMBIENT_OCCLUSION) and anisotropic filtering combo
// (IDC_PORT_ANISOTROPY) from kPortDialogExtensionsRc. Anti-aliasing is VideoSettings::anti_alias (its list is on this page).
inline constexpr int32_t kAnisotropyChoices[] = {0, 2, 4, 8, 16};  // 0 = off (the materials' own sampler state)
// [port: Gabriel] Render Scale combo (IDC_PORT_RENDER_SCALE): percent of the window's pixels the 3D scene is drawn with
// (render::RecordOptions::render_scale; 75 at 3840 x 2160 = 3326 x 1871). 100 = native. HUD and dialogs stay native.
inline constexpr int32_t kRenderScaleChoices[] = {50, 60, 67, 75, 85, 100};

// [port: Gabriel] Named levels for the options that were 0..100 sliders. The stored values stay 0..100 (the profile file and
// the renderer's mappings in game_display.hpp are unchanged); a list shows the level a stored value falls in, and picking a
// level stores its `value`. `from` is the lowest stored value that level covers, so a value from an older profile or a
// slider-era preset lands on the level the renderer already treated it as.
struct LevelChoice {
    int32_t value;
    int32_t from;
    const char32_t* label;     // the English, or the stand-in of `key`
    const char* key = nullptr;  // #45 t08: a MasterTextFile key for the label where retail has one (TEXT_OFF / LOW / HIGH)
};
// [port-text-begin: the port's video-list labels (shown through level_items: the key's text, else port_text; the upscale
// ratios are numbers, appended as written); Off, Low and High carry retail's TEXT_OFF / TEXT_LOW / TEXT_HIGH, the table
// has no Medium, Ultra, On or upscaler names]
// [port: Gabriel 2026-11-13] Anti-aliasing: one list, one choice - Off, SMAA, TAA, MSAA 2x / 4x / 8x - each at one fixed
// quality (game_display.hpp apply_aa_options; the original has no anti-aliasing option). The stored value is the mode below
// (VideoSettings::anti_alias, profile key "aa_mode"). An MSAA count the device cannot do is drawn with the largest one it can
// (render::Renderer::msaa_samples), so the list is the same on every device.
inline constexpr LevelChoice kAntiAliasChoices[] = {{kAaOff, kAaOff, U"Off", "TEXT_OFF"}, {kAaSmaa, kAaSmaa, U"SMAA"},
                                                    {kAaTaa, kAaTaa, U"TAA"},       {kAaMsaa2, kAaMsaa2, U"MSAA 2x"},
                                                    {kAaMsaa4, kAaMsaa4, U"MSAA 4x"}, {kAaMsaa8, kAaMsaa8, U"MSAA 8x"}};
// [port: Gabriel 2026-11-13] Upscaling, two lists apart from Anti-aliasing: the upscaler type (VideoSettings::upscaler, profile
// key "upscaler") and its quality level (VideoSettings::upscale_quality, key "upscale_quality"). AMD FSR (4.1 where the GPU
// supports it, else 3.1) or Intel XeSS Super Resolution draws the scene at the level's lower resolution and upscales it; an
// upscaler is its own anti-aliasing, so while one is on the Anti-aliasing and Render Scale lists are greyed out (and the
// Quality list while it is off). Where the upscaler cannot run the frame is drawn at full resolution with TAA. The quality
// levels have the same names for both; their ratios differ (kUpscaleRatioLabels).
inline constexpr LevelChoice kUpscalerChoices[] = {
    {kUpscalerOff, kUpscalerOff, U"Off", "TEXT_OFF"}, {kUpscalerFsr, kUpscalerFsr, U"AMD FSR"}, {kUpscalerXess, kUpscalerXess, U"Intel XeSS"}};
inline constexpr LevelChoice kUpscaleQualityChoices[] = {{kUpscaleNative, kUpscaleNative, U"Native AA"},
                                                         {kUpscaleQuality, kUpscaleQuality, U"Quality"},
                                                         {kUpscaleBalanced, kUpscaleBalanced, U"Balanced"},
                                                         {kUpscalePerformance, kUpscalePerformance, U"Performance"},
                                                         {kUpscaleUltra, kUpscaleUltra, U"Ultra Perf."}};
// The per-dimension ratio shown after each quality level, by upscaler (render::upscale_ratio): FSR, then XeSS.
inline constexpr const char32_t* kUpscaleRatioLabels[2][5] = {{U"1x", U"1.5x", U"1.7x", U"2x", U"3x"},
                                                              {U"1x", U"1.7x", U"2x", U"2.3x", U"3x"}};
// The seven detail options. Four levels where the renderer has four steps (Shader) or a continuous scale (Particle, Mesh,
// Environment); three where it has three (Texture: top mips skipped 2 / 1 / 0, Water: reflection targets 0 / 1 / 2);
// Shadow has the four positions of retail's slider, its ShadowDetail 0..3 (#1023; game_display.hpp shadow_level): Off draws
// no shadows, Low / Medium / High draw them, the blob-shadow types below their Blob_Shadow_Below_Detail_Level as blobs
// (render/blob_shadows.hpp). Each list ends at the value the old slider's Max stood for.
inline constexpr LevelChoice kLevels4[] = {
    {0, 0, U"Low", "TEXT_LOW"}, {40, 17, U"Medium"}, {75, 50, U"High", "TEXT_HIGH"}, {100, 84, U"Ultra"}};
inline constexpr LevelChoice kLevels3[] = {{0, 0, U"Low", "TEXT_LOW"}, {40, 25, U"Medium"}, {100, 75, U"High", "TEXT_HIGH"}};
inline constexpr LevelChoice kTextureChoices[] = {
    {0, 0, U"Low - quarter size"}, {40, 25, U"Medium - half size"}, {100, 75, U"High - full size"}};
inline constexpr LevelChoice kShadowChoices[] = {
    {0, 0, U"Off", "TEXT_OFF"}, {40, 17, U"Low", "TEXT_LOW"}, {75, 50, U"Medium"}, {100, 84, U"High", "TEXT_HIGH"}};
// [port-text-end]
// The index of the level a stored value falls in.
constexpr size_t level_index(std::span<const LevelChoice> choices, int32_t value) {
    size_t k = 0;
    for (size_t i = 1; i < choices.size(); ++i)
        if (value >= choices[i].from) k = i;
    return k;
}

struct AdvancedVideoSettings {
    int32_t particle = 100, mesh = 100, texture = 100, water = 100, shader = 100, shadow = 100, environment = 100;
    bool soft_shadows = true, heat_distortion = true, bloom = true;
    bool ambient_occlusion = false;
    int32_t anisotropy = 0;  // one of kAnisotropyChoices
    int32_t render_scale = 100;  // percent of the window's pixels, one of kRenderScaleChoices (a stored other value is kept)
    friend bool operator==(const AdvancedVideoSettings&, const AdvancedVideoSettings&) = default;
};
// The overall quality levels of the Video dialog's Detail Level list: each one sets all seven detail options to its value
// (the checks, anti-aliasing and anisotropy are left alone). A mix that is none of them reads as Custom.
inline constexpr int32_t kQualityPresets[] = {0, 40, 75, 100};  // Low, Medium, High, Ultra
inline constexpr size_t kQualityCount = 4;
inline constexpr size_t kQualityCustom = kQualityCount;  // the list's last row
// t43 [port]: the Detail value kept in the profile is the rounded mean of the seven, so equal options give back exactly that
// value. [inferred: what the original's Detail slider shows after a custom mix is not recovered].
constexpr int32_t advanced_detail_level(const AdvancedVideoSettings& s) {
    return (s.particle + s.mesh + s.texture + s.water + s.shader + s.shadow + s.environment + 3) / 7;
}
constexpr void set_advanced_detail(AdvancedVideoSettings& s, int32_t detail) {
    s.particle = s.mesh = s.texture = s.water = s.shader = s.shadow = s.environment = detail;
}
// Which quality level the seven options make: the preset whose levels they all fall in, else kQualityCustom.
constexpr size_t quality_level(const AdvancedVideoSettings& s) {
    for (size_t p = 0; p < kQualityCount; ++p) {
        const int32_t v = kQualityPresets[p];
        if (level_index(kLevels4, s.particle) == level_index(kLevels4, v) && level_index(kLevels4, s.mesh) == level_index(kLevels4, v) &&
            level_index(kLevels4, s.shader) == level_index(kLevels4, v) && level_index(kLevels4, s.environment) == level_index(kLevels4, v) &&
            level_index(kLevels3, s.water) == level_index(kLevels3, v) && level_index(kTextureChoices, s.texture) == level_index(kTextureChoices, v) &&
            level_index(kShadowChoices, s.shadow) == level_index(kShadowChoices, v))
            return p;
    }
    return kQualityCustom;
}
// [port: Gabriel] camera / controls settings (docs/DECISIONS.md "Camera and controls"): galactic and tactical field of view
// (degrees: galactic horizontal, tactical as TacticalCameras.xml - defined for 4:3) for GalacticCameraController::
// set_fov_deg / TacticalCameraController::set_fov_override, and the queue modifier (Bindings::set_queue_mods).
struct CameraSettings {
    float galactic_fov_deg = 26.565f;  // atan(0.5), the original
    float tactical_fov_deg = 55.0f;
    uint8_t queue_mods = kModShift;
    // [port: Gabriel, 2026-11-13] IDC_PORT_SHOW_PATH_LINES: draw the planned route (the sim's path, unit to destination)
    // of every moving unit of the local player, one line per squadron / company, in tactical battles (space and land), as in the "Empire at War Remake" mod. Off by default: the original
    // only draws the line of a queued waypoint path (legacy docs/re/UI.md 1.5).
    bool show_path_lines = false;
    // [port: Gabriel, 2026-11-22, #175] IDC_PORT_FLEET_GROUPS: fleet groups in the tactical battles of games started
    // afterwards (docs/DECISIONS.md "Fleet groups"). Off by default.
    bool fleet_groups = false;
    // [port] Tactical camera rework (docs/camera-rework-proposal-v2.md): Current Controls is the rollout default;
    // Tactical 360 is opt-in, with its own LMB + RMB chord-orbit toggle (never conflicting with retail Gameplay Options).
    // [port] Current Controls stays the default for new profiles (#1183); chord orbit is on by default, so Tactical 360
    // orbits with LMB + RMB once chosen (#1181). It acts only in Tactical 360. docs/DECISIONS.md "Tactical camera rollout".
    TacticalCameraMode tactical_camera_mode = TacticalCameraMode::CurrentControls;
    bool chord_orbit = true;
    // [port: Gabriel 2026-12-04, #157] the last fleet cohesion the player chose in a space battle (O or the HUD line;
    // true = Tight): a new game starts with it (docs/DECISIONS.md "Fleet cohesion"). No dialog control; Loose by default.
    bool fleet_cohesion = false;
    friend bool operator==(const CameraSettings&, const CameraSettings&) = default;
};
inline constexpr float kTacticalFovMinDeg = 30.0f, kTacticalFovMaxDeg = 110.0f;

// [port: Gabriel] the port's own dialog IDD_PORT_CAMERA_CONTROLS_DIALOG (FOV sliders, key capture for Pause and the
// camera yaw / pitch / roll hotkey slots, queue-modifier combo). Merge it into the script after GUIDialogs.rc
// (DialogScript::merge); the options menus then show it in the slot of the hidden Mods / Network option.
// the same script holds IDD_PORT_MODS_DIALOG (mod picker) and IDD_PORT_BENCH_DIALOG (benchmark screen); neither is
// exposed on the main menu (#1522).
extern const char* const kPortDialogsRc;
inline constexpr const char* kPortControlsDialog = "IDD_PORT_CAMERA_CONTROLS_DIALOG";
inline constexpr const char* kPortModsDialog = "IDD_PORT_MODS_DIALOG";
inline constexpr const char* kPortBenchDialog = "IDD_PORT_BENCH_DIALOG";
// [port: Gabriel] controls the port adds to shipped dialogs: IDD_VIDEO_OPTIONS_DIALOG gets the V-sync mode combo
// (IDC_PORT_VSYNC_MODE), the frame rate cap list and slider (IDC_PORT_FRAME_CAP, IDC_PORT_FRAME_CAP_SLIDER), a live 0..100 value beside the Gamma slider
// (IDC_PORT_GAMMA_VALUE; the shipped Low / Max captions only name the slider's ends) and a display line
// (IDC_PORT_DISPLAY_INFO: refresh rate and the swap mode in use), the display mode list (IDC_PORT_WINDOW_MODE,
// WindowMode) in place of the hidden IDC_WINDOWED_MODE check and the UI scale list (IDC_PORT_UI_SCALE, kUiScaleChoices).
// Display / Graphics split (Gabriel, 2026-11-13): the options menus' Video button is Display and opens IDD_VIDEO_OPTIONS_DIALOG
// with the display settings only (its Anti-Aliasing and Detail Level rows, Advanced and Auto Detect buttons are hidden, the
// rows under them move up); a Graphics button the port adds under it (IDC_PORT_MAIN_OPTIONS_GRAPHICS /
// IDC_PORT_IN_GAME_OPTIONS_GRAPHICS) opens IDD_ADVANCED_VIDEO_OPTIONS_DIALOG as the Graphics page. That page gets the
// Detail Level list (IDC_PORT_DETAIL_LEVEL: Low / Medium / High / Ultra / Custom, a preset for the seven lists, see
// kQualityPresets), a list in place of each of the seven detail sliders (IDC_PORT_<NAME>_DETAIL, the level lists above), the
// Anti-Aliasing list (IDC_PORT_ANTI_ALIASING: kAntiAliasChoices), the Upscaler and Upscaler Quality lists
// (IDC_PORT_UPSCALER: kUpscalerChoices, IDC_PORT_UPSCALE_QUALITY: kUpscaleQualityChoices), the render scale and
// anisotropic filtering combos and the ambient occlusion check (AdvancedVideoSettings). Add with DialogScript::extend after GUIDialogs.rc is loaded.
extern const char* const kPortDialogExtensionsRc;

// IDC_SCROLL_SPEED_SLIDER: the dialog slider runs 0..100; the original option is 0..3 with Defaults = 1.0
// (legacy docs/re/P1_CAMERA_INPUT.md §2.1, §3.1). The port maps it piecewise linearly so the default position is exactly 1.0:
// 0..kDefaultScrollSpeedSlider -> 0..1, kDefaultScrollSpeedSlider..100 -> 1..3 (clamped). Feed the result to
// CameraTuning::scroll_speed_option (the camera uses at least 0.1).
inline constexpr int32_t kDefaultScrollSpeedSlider = 33;
float scroll_speed_option_from_slider(int32_t slider);

struct GameplaySettings {
    int32_t game_speed = 50, strategic_speed = 50, scroll_speed = kDefaultScrollSpeedSlider;  // 0..100
    int32_t difficulty = 1;  // 0 easy, 1 normal, 2 hard
    // absolute_scroll: IDC_ABSOLUTE_SCROLLING, on by default (§3.1). The Defaults button restores these values.
    // auto_resolve: IDC_AUTORESOLVE "Auto-Resolve" = always auto-resolve my battles, off by default (#467, profile byte
    // 0x140a7c46f, docs/re/GAMEPLAY_OPTIONS_AND_MOUSE.md t09). abilities_autofire: IDC_ABILITIES_DEFAULT_TO_AUTOFIRE, on
    // by default (#473: profile +0x246 = 1, the Defaults button passes 1).
    bool auto_resolve = false, delay_tooltips = false, absolute_scroll = true, alternate_mouse = false,
         right_button_scroll = false, both_buttons_rotate = false, simplified_colors = false, abilities_autofire = true;
};
// IDD_CAMPAIGN_ADVANCED_OPTIONS_DIALOG = the game options record (legacy docs/re/SKIRMISH_SETUP.md, GMM+0xbc: +0 start credits,
// +4 start tech, +8 max tech, +0xc auto-resolve 0 always / 1 never / 2 ask / 3 overwhelming odds (BATTLE_TRANSITIONS §1.6),
// flag 0x10 random events); defaults GameConstants MP_Default_Credits / _Start_Tech_Level / _Max_Tech_Level /
// _Allow_Auto_Resolve / _Allow_Random_Events. [port] the credits slider runs Min_Skirmish_Credits..Max_Skirmish_Credits
// in steps of 1000 (the original's range is not recovered); max tech >= start tech. mcx4 t19 (MCX5_RE_ANSWERS Q3.1 [H],
// readers 0xed4b0 / 0xed610): the tech sliders span the campaign's [Min_Custom_Tech_Level - adj, Max_Custom_Tech_Level -
// adj], adj = the selected faction's Displayed_Tech_Level_Adjustment (TechSliderRange).
inline constexpr int32_t kAutoResolveAlways = 0, kAutoResolveNever = 1, kAutoResolveAsk = 2, kAutoResolveOdds = 3;
struct TechSliderRange {
    int32_t lo = 1, hi = 5;  // slider bounds (already shifted by the adjustment)
    int32_t adjustment = 0;  // the faction's Displayed_Tech_Level_Adjustment
    friend bool operator==(const TechSliderRange&, const TechSliderRange&) = default;
};
// The range for a campaign choice and its faction's adjustment (hi never below lo).
TechSliderRange tech_slider_range(const CampaignChoice& c, int32_t adjustment);
struct GameOptionsSetup {
    int32_t credits = 6000, start_tech = 1, max_tech = 5, auto_resolve = kAutoResolveAsk;
    bool random_events = false;
    int32_t min_credits = 2000, max_credits = 8000;  // the slider range (host)
    // mcx8 t10 (AI_GALACTIC_TOKENS §4, MCX5_RE_ANSWERS Q3.1 [H]): retail's settings flag 0x20 "an option was changed":
    // set by every slider / checkbox event of the dialog, cleared by IDC_DEFAULTS_BUTTON and after a campaign start has
    // copied the options. Set: the game uses these values (else the campaign's own) and Game.InterventionsEnabled is
    // random_events. [port] the port keeps Accept / Cancel: a change counts once the dialog is accepted.
    bool set = false;
    friend bool operator==(const GameOptionsSetup&, const GameOptionsSetup&) = default;
};
// IDD_INTERNET_STAGING_DIALOG_ADVANCED_SKIRMISH_OPTIONS (opened by the skirmish staging screen's Select Options,
// retail 0xea8d0) = the skirmish part of the game options record (legacy docs/re/SKIRMISH_SETUP.md §0, legacy docs/re/UI.md 9.7): start credits, the win
// condition (0x12 all units, 0x13 all base structures, 0x14 command HQ, 0x15 control points, 0x16 star base; the rows a game
// type offers: Land 0x12..0x14, Space 0x12 / 0x16, Capture Control Points 0x15 only), and the flags heroes (0x1), free starting
// units (0x2), super weapons (0x4), pre-built base (0x8). Defaults GameConstants MP_Default_* (host). The HQ condition forces
// the pre-built base on; the Space type unchecks and disables it (0x4aceb0).
struct SkirmishOptionsSetup {
    int32_t credits = 6000;
    int32_t win_condition = 0;  // 0 = the game type's default (MP_Default_Land / Space_Tactical_Win_Condition: 0x13 / 0x16)
    int32_t land_default_win = 0x13, space_default_win = 0x16;  // those defaults (host: GameConstants)
    bool heroes = true, starting_units = true, super_weapons = true, prebuilt_base = true;
    int32_t min_credits = 2000, max_credits = 8000;  // the slider range (host: Min_ / Max_Skirmish_Credits)
    bool set = false;  // Accept was pressed (else the host's defaults)
    friend bool operator==(const SkirmishOptionsSetup&, const SkirmishOptionsSetup&) = default;
};
inline constexpr int32_t kWinAllUnits = 0x12, kWinAllStructures = 0x13, kWinCommandHq = 0x14, kWinControlPoints = 0x15,
                         kWinStarbase = 0x16;
// [port: Gabriel] one level of the saved games tree (SaveGameInfo::groups, outermost first). Saves with the same keys up to
// a level share that level's group; its row shows the first such save's label and icon.
struct SaveGroupLevel {
    std::string key;       // the group among its siblings
    std::u32string label;  // group row text
    std::string icon{};    // group row icon texture ("" = none)
};
struct SaveGameInfo {
    std::string name;      // save identifier (host)
    std::u32string label;  // list text
    std::string icon{};    // [port: Gabriel] row icon texture (the save's faction; "" = none)
    std::vector<SaveGroupLevel> groups{};  // [port: Gabriel] the groups the save is listed in (empty = top level)
};
struct SkirmishMapInfo {
    std::string map;       // map file / id (what StartSkirmish carries)
    std::u32string label;  // list text; empty = the row text is built from name_key / players / map (FrontEnd, legacy docs/re/UI.md 9.3 / 9.4)
    uint32_t max_players = 2;
    // p4ui t06 (legacy docs/re/UI.md section 9). The skirmish staging list shows the rows of one tab (`custom`), space maps first.
    std::string name_key{}; // the map's name text key (UTF-8, mini 08), "" = none: the row shows the file name
    uint32_t players = 0;   // player count for the "(N) " prefix, 0 = use max_players
    bool custom = false;    // Custom tab (true) or Official tab (false)
    bool space = false;     // a space map: listed under the Space game type, else under Land
    // ccpgt t02 (legacy docs/re/UI.md 9.4 / 9.7): a land map whose game-mode tag (mini 0A) is CONTROL: also listed under Capture Control Points.
    bool control = false;
};
// The skirmish game types of IDC_GAME_TYPE_LIST (legacy docs/re/UI.md 9.4 / 9.7: the retail item data).
inline constexpr int32_t kSkirmishGameLand = 2, kSkirmishGameSpace = 3, kSkirmishGameControl = 4;
// p4uim t03 (legacy docs/re/UI.md section 9.6): what IDC_IMAGE shows for the selected map. `texture` is the image the host chose
// (<stem>.tga, else the map's embedded image, else Generic_Space / Generic_Land.tga; "" = none); `starts` are the start
// positions as 0..1 fractions of the image (x right, y down), drawn over it as the numbers 1..N when the map has them
// (mini 12, legacy docs/re/UI.md 9.6.1).
struct SkirmishPreview {
    std::string texture;
    std::vector<Vec2f> starts;
};

struct MenuAction {
    enum class Kind : uint8_t {
        StartCampaign,   // campaign, faction, difficulty
        StartSkirmish,   // map, factions (player order), difficulty
        StartTutorial,   // campaign
        LoadGame,        // save
        SaveGame,        // save (name typed or selected)
        DeleteSave,      // save
        ResumeGame,
        QuitToMainMenu,
        ExitGame,
        ShowCredits,
        PreviewAudio,    // audio (slider moved; live preview)
        ApplyAudio,      // audio
        ApplyVideo,      // video
        ApplyGameplay,   // gameplay
        KeybindingsChanged,  // the HotkeyTable (and Bindings) were updated
        // P4 completion (2026-10-27), appended:
        ApplyAdvancedVideo,  // advanced
        ApplyCamera,         // [port: Gabriel] camera (FOVs, queue modifier); hotkeys changed too -> KeybindingsChanged
        // modc t08 (IDD_PORT_MODS_DIALOG), appended:
        CheckMod,   // mod: the picker row selected (ModPickerEntry::id; "" = the base game) wants its load report
        LaunchMod,  // mod: restart with that mod (the host builds the MODPATH= / STEAMMOD= arguments)
        // #62 t01 (options dialog 0x81c20, dialog event 5 [H]), appended: a released SFX / dialog volume slider
        TestAudioSfx,     // play GUI_Audio_Options_SFX_Test
        TestAudioSpeech,  // stream Test_Speech_ENG.MP3
        StopAudioTest,    // the audio dialog closed (OK, Cancel, Esc): stop the speech stream (0x81bd0 -> 0x22d260 [H])
        // #452 (docs/re/SINGLE_PLAYER_DIALOGS.md "IDD_MAIN_CAMPAIGN_DIALOG", 0xe9920 [H]), appended: the first New Campaign
        // click asked TEXT_SUGGEST_TUTORIAL; the host writes "-1" to the profile's TutorialsPlayed and saves the profile.
        TutorialSuggested,
        // #160 (IDD_PORT_BENCH_DIALOG), appended: Run pressed on a runnable row (BenchMenuEntry::id in `bench`).
        RunBenchmark,
    };
    Kind kind = Kind::ResumeGame;
    std::string campaign, faction, map, save;
    std::string mod;  // CheckMod / LaunchMod
    std::string bench;  // RunBenchmark: the row's id
    std::vector<std::string> factions;
    // StartSkirmish: the colour index (0..8, a GameConstants MP_Color_* entry) of each player, in player order.
    std::vector<int32_t> colors;
    // StartSkirmish: per playing slot in slot order, its team (1-based); factions / colors list the same slots
    // (slot 0 = the local player, 1 = the first AI, then the AI slots the player opened).
    std::vector<int32_t> teams;
    // StartSkirmish: the game type selected (kSkirmishGameLand / Space / Control).
    int32_t game_type = kSkirmishGameLand;
    int32_t difficulty = 1;
    AudioVolumes audio;
    VideoSettings video;
    GameplaySettings gameplay;
    AdvancedVideoSettings advanced;
    CameraSettings camera;
    GameOptionsSetup game_options;  // StartCampaign / StartSkirmish (set = Accepted on the advanced options)
    // StartSkirmish: the skirmish options dialog's values (set = false: never accepted, the host's defaults).
    SkirmishOptionsSetup skirmish_options;
    // StartSkirmish: per playing slot (same order as factions), the AI difficulty 0 Easy / 1 Medium / 2 Hard of
    // the slot combo (TEXT_EASY / MEDIUM / HARD_AI_PLAYER; slot 0, the local player, carries 1). `difficulty` = slot 1's.
    std::vector<int32_t> difficulties;
};
const char* menu_action_name(MenuAction::Kind k);

// one row of the mod picker (IDD_PORT_MODS_DIALOG). The host lists the base game first (id "") and every
// installed mod (alamo_game: the rows of vfs::ModCatalog).
struct ModPickerEntry {
    std::string id;         // what CheckMod / LaunchMod report ("" = the base game, no mod)
    std::u32string label;   // the row text
    bool active = false;    // the data loaded now (the row is marked; Launch is off for it)
};
// #160: one row of the benchmark screen (IDD_PORT_BENCH_DIALOG), in the host's order (alamo_game: Full run, then each
// scene). A row that cannot run shows `note` in the results list instead of the results, and Run stays off for it.
struct BenchMenuEntry {
    std::string id;                   // what RunBenchmark reports
    std::u32string label;             // the row text
    bool runnable = true;
    std::vector<std::u32string> note;  // why it cannot run and how to fix that
};
struct SkirmishFaction {
    std::string name;     // Factions.xml Name (what StartSkirmish reports)
    std::string text_id;  // Text_ID ("" = the TEXT_FACTION_<NAME> guess, then the name)
    std::string map_preview_icon = {};  // Multiplayer_Map_Preview_Icon: the symbol on the skirmish setup's map picture
};
std::string faction_label_key(const TextDatabase& text, std::string_view faction, std::string_view text_id,
                              std::span<const SkirmishFaction> alternatives = {});

std::pair<std::u32string, Rgba8> chart_faction(const TextDatabase& text, std::string_view name, std::string_view text_id,
                                              std::string_view color, Rgba8 fallback);

// modc t47 (SKIRMISH_SETUP §2.8): the local skirmish slot's faction and colour kept between runs (retail keeps both in the
// player profile). [port] the faction by name, not by row: a mod with another faction list falls back to row 0.
struct SkirmishProfile {
    std::string faction;   // "" = never stored (row 0, as a fresh retail profile)
    int32_t colour = -1;   // colour index 0..8, -1 = never stored (the slot index)
};
// #1928: async save eligibility state for IDD_SAVE_GAME_DIALOG.
enum class SaveEligibility : uint8_t { Allowed, Pending, Blocked };
struct SaveEligibilityStatus {
    SaveEligibility state = SaveEligibility::Allowed;
    std::u32string text;
    uint64_t dialog_instance = 0;  // 0 = apply to current open dialog; >0 = must match active save_dialog_instance_
};
struct MenuProviders {
    std::function<std::vector<SaveGameInfo>()> saves;
    std::function<SkirmishProfile()> skirmish_profile;  // null = a fresh profile
    // N1 / t09: save_blocker = "" when the game can be saved now, else why not (asked when the Save dialog opens);
    // save_exists = a save of this name exists (Save then asks to overwrite). Null: always allowed / never asks.
    std::function<std::u32string()> save_blocker;
    // #1928: async save eligibility; when set, replaces save_blocker on Save dialog open and receives the monotonic
    // dialog_instance. save_dialog_closed notifies the host when the Save dialog closes so pending requests can retire.
    std::function<SaveEligibilityStatus(uint64_t dialog_instance)> save_eligibility_start;
    std::function<void(uint64_t dialog_instance)> save_dialog_closed;
    std::function<bool(const std::string&)> save_exists;
    std::function<std::vector<SkirmishMapInfo>()> skirmish_maps;
    // the 9 GameConstants MP_Color_* entries (the host palette) the skirmish colour combos offer; null / empty:
    // the combos stay hidden.
    std::function<std::vector<Rgba8>()> player_colors;
    // the preview of a map row (null: no image). Called when the selection changes; the host caches.
    std::function<SkirmishPreview(const SkirmishMapInfo&)> skirmish_preview;
    std::function<AudioVolumes()> audio;
    std::function<VideoSettings()> video;
    std::function<GameplaySettings()> gameplay;
    GameOptionsSetup game_option_defaults;  // the advanced options' defaults and slider range (host: GameConstants)
    SkirmishOptionsSetup skirmish_option_defaults;  // the skirmish options' defaults and slider range (host)
    std::function<AdvancedVideoSettings()> advanced_video;  // null: defaults
    std::function<CameraSettings()> camera_settings;        // [port: Gabriel] null: defaults
    HotkeyTable* hotkeys = nullptr;  // edited by the keyboard dialogs (Accept)
    Bindings* bindings = nullptr;    // synced with apply_to_bindings on Accept
    // the faction combos of the skirmish and the campaign staging dialogs. The host fills it from the data (alamo_game: the Is_Playable,
    // non-neutral factions in FactionFiles.xml order, each with its Text_ID); empty = the combos stay empty and the
    // StartSkirmish action names no faction (the host's default_skirmish_faction).
    std::vector<SkirmishFaction> skirmish_factions;
    // a faction's Displayed_Tech_Level_Adjustment (Factions.xml, +0x2FB0) by name; null = 0 for every faction.
    std::function<int32_t(std::string_view faction)> tech_adjustment;
    // #1535: a faction's Factions.xml <Text_ID> by name; null or empty falls back to skirmish_factions, TEXT_FACTION_<NAME>, then the name.
    std::function<std::string(std::string_view faction)> faction_text_id;
    // the mod picker's rows; null = no Mods button on the main menu.
    std::function<std::vector<ModPickerEntry>()> mods;
    // #160: the benchmark screen's rows (asked each time it opens); null = no Benchmark button on the main menu.
    std::function<std::vector<BenchMenuEntry>()> bench_scenes;
    // #452: the profile's TutorialsPlayed (retail's options key); "" = never asked, so FoC's New Campaign asks
    // TEXT_SUGGEST_TUTORIAL first. Null = not empty (no question).
    std::function<std::string()> tutorials_played;
    bool demo = false;               // show IDC_MAIN_MENU_PLAY_DEMO instead of Single Player
};

// Keyboard dialogs: IDC_EDIT_* control -> hotkey slot (-1 when the port table has no entry).
int32_t keyboard_edit_slot(std::string_view control_id);
// #45 t08 (the retail key-label builder FUN_1400aa720, which references every TEXT_KEY_* name [M]): a binding's label from
// the MasterTextFile key names, retail's English stand-in when `text` lacks one ("Ctrl + A", "F12", "Subtract"; an unbound
// slot TEXT_KEY_UNDEFINED "Not Set!"). Letters, digits and symbols are the character itself; keys retail has no name for
// are the port's English ("Pause", "Esc", "Key 7").
std::u32string hotkey_label(const HotkeyBinding& b, const TextDatabase* text = nullptr);
// UI5 t05 [port]: an English name for a hotkey slot (its hotkeys.cpp name with "Ability_" / "FoC" dropped and spaces
// between words: "Ability_SpreadOut" -> "Spread Out", "Taunt1" -> "Taunt 1"), for the "already in use" question.
std::u32string hotkey_action_label(uint16_t slot);
// the retail label text id of a slot ("TEXT_SELECT_LIKE"; a derived group slot gives its group's), nullptr for
// the port's own slots 153..
const char* hotkey_action_text_id(uint16_t slot);

class FrontEnd {
public:
    void init(GuiManager& gui, CampaignMenu menu, MenuProviders providers);
    void show_main_menu();
    void show_skirmish_setup();   // in place of the open menu dialog, filled as on the first visit
    void show_pause_menu();       // in-game menu (IDD_GAME_OPTIONS_DIALOG) over the HUD
    void close_pause_menu();
    bool pause_menu_open() const;
    void set_in_game(bool g) { in_game_ = g; }
    const CampaignMenu& campaigns() const { return menu_; }
    // #452: the campaign FoC's New Campaign dialog (IDD_MAIN_CAMPAIGN_DIALOG) starts, nullptr when the data lacks the
    // dialog or the campaign (New Campaign then opens IDD_CAMPAIGN_SELECTION_DIALOG).
    const CampaignChoice* main_campaign() const;
    // Scripted menu clicks need the same localized row order as the staging dialog.
    const CampaignMenu& campaign_menu() const { return menu_; }

    // Consumes this frame's GUI events (and, for the key-capture fields, the raw key presses). Call after
    // GuiManager::update.
    void update(std::span<const GuiEvent> events, const InputFrame& raw, std::vector<MenuAction>& out);
    // Dialog the flow is on (topmost), "" when none.
    std::string top() const;
    // [port: Gabriel] t12: the "keep these settings?" confirmation after a resolution change (IDD_DIALOG_BOX2_CENTERED with
    // TEXT_RESOLUTION_CHANGED_CONFIRMATION and a TEXT_REVERTING_IN_X_SECONDS countdown on InputFrame::time). Yes keeps, No /
    // Esc / the timeout re-apply the previous resolution (an ApplyVideo that the host also stores).
    bool resolution_confirm_open() const { return video_.res_confirm_; }
    // N1 / t09: re-reads the saves provider into an open save / load dialog (the host deleted or wrote a save).
    void refresh_saves();
    // #1928: delivers an async save-eligibility update to the open Save dialog (ignored if closed or dialog_instance mismatches).
    void set_save_eligibility(SaveEligibilityStatus status);
    uint64_t save_dialog_instance() const { return saves_.dialog_instance(); }
    double resolution_confirm_remaining() const { return video_.remaining(); }
    // the row of `map` (its SkirmishMapInfo::map, case-insensitive) in the skirmish staging list as shown now
    // (active tab, sorted), -1 when that map is not listed there. Valid while the skirmish dialog is open.
    int32_t skirmish_map_row(std::string_view map) const;
    // Which tab the skirmish staging list shows: false Official (the dialog's state when it opens), true Custom.
    bool skirmish_custom_tab() const { return skirmish_.custom_tab_; }
    // the game type IDC_GAME_TYPE_LIST selects (the list shows the maps of that type): true Space, false Land
    // or Capture Control Points. A dialog opened for the first time starts on Land; later on the type selected last,
    // remembered at once (legacy docs/re/UI.md 9.7).
    bool skirmish_space_type() const { return skirmish_.game_type_ == kSkirmishGameSpace; }
    // the selected game type (kSkirmishGameLand / Space / Control) and the IDC_GAME_TYPE_LIST row of `type`
    // (the rows are sorted by their text, LBS_SORT, legacy docs/re/UI.md 9.7), -1 when not listed.
    int32_t skirmish_game_type() const { return skirmish_.game_type_; }
    int32_t skirmish_game_type_row(int32_t type) const;
    // the colour index shown in skirmish slot `slot` (0..7), -1 when the slot is not shown.
    int32_t skirmish_colour(int32_t slot) const;
    // the open campaign staging dialog's IDC_FACTION_COMBO row of the selected set's first campaign, -1 without one.
    int32_t staging_faction_row() const;
    // the load report of picker row `id` (lines as the host formats them). Kept per id; shown when that row is
    // selected, and Launch is enabled once the selected row has one (never for the active row).
    void set_mod_report(std::string_view id, std::vector<std::u32string> lines);
    // The picker row selected now ("" = the base game or no picker open).
    const std::string& selected_mod() const { return mods_.mod_selected_; }
    // #160: the benchmark screen's results list (the host's lines of the last run, every scene of a full run); kept until
    // the next call and shown whenever a runnable row is selected.
    void set_bench_results(std::vector<std::u32string> lines);

private:
    void go(std::string_view dialog);    // replace the top dialog
    GuiDialog* push(std::string_view dialog);
    void pop();
    void on_click(const GuiEvent& e, std::vector<MenuAction>& out);
    void on_cancel(const GuiEvent& e, std::vector<MenuAction>& out);
    void setup(GuiDialog& d);
    void close_multiplayer_gap(GuiDialog& d);
    void back_to_pause_menu();  // #1095: No / Esc on the in-game quit question reopen the Esc menu
    int32_t difficulty_of(const GuiDialog& d) const;
    std::u32string text(std::string_view key) const;
    std::u32string text_or(std::string_view key, std::u32string fallback) const;  // the text database's entry, else fallback
    std::u32string faction_label(std::string_view faction) const;


    enum class Question { None, Exit, Main, Overwrite, Delete, Rebind, SuggestTutorial };
    Question question_ = Question::None;

    struct Screen {
        virtual ~Screen() = default;
        virtual bool handles(std::string_view n) const = 0;
        virtual void setup(FrontEnd& host, GuiDialog& d) = 0;
        virtual void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) = 0;
    };
    Screen* screen(std::string_view n);

    struct Skirmish final : Screen {
        std::u32string skirmish_row_text(FrontEnd& host, const SkirmishMapInfo& m) const;
        void fill_skirmish_maps(FrontEnd& host, GuiDialog& d);
        int32_t skirmish_map_row(std::string_view map) const;
        void fill_skirmish_game_types(FrontEnd& host, GuiDialog& d);
        int32_t skirmish_game_type_row(int32_t type) const;
        void fill_skirmish_colours(GuiDialog& d);
        int32_t skirmish_colour(int32_t slot) const;
        void fill_skirmish_preview(FrontEnd& host, GuiDialog& d);
        void mark_skirmish_starts(const FrontEnd& host, GuiDialog& d) const;
        void resolve_skirmish_colours(GuiDialog& d);
        void fill_skirmish_options(FrontEnd& host, GuiDialog& d, const SkirmishOptionsSetup& o);
        void skirmish_options_rules(GuiDialog& d) const;
        SkirmishOptionsSetup read_skirmish_options(FrontEnd& host, const GuiDialog& d) const;
        void fill_skirmish_slots(FrontEnd& host, GuiDialog& d);
        bool skirmish_slot_open(const GuiDialog& d, int32_t slot) const;
        void fill_skirmish(FrontEnd& host, GuiDialog& d);
        bool handles(std::string_view n) const override;
        void setup(FrontEnd& host, GuiDialog& d) override;
        void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) override;

        std::vector<SkirmishMapInfo> maps_;
        std::vector<size_t> map_view_;   // skirmish list rows -> index into maps_ (active tab, sorted)
        bool custom_tab_ = false;        // skirmish list: Custom tab active
        int32_t game_type_ = kSkirmishGameLand;
        int32_t skirmish_slots_ = 2;  // player rows shown (the selected map's players, 2..8)
        std::vector<std::u32string> skirmish_factions_;  // the faction combo rows
        int32_t local_faction_row_ = 0;  // the profile's faction row for slot 0 (0 = none stored or not in the list)
        SkirmishOptionsSetup skirmish_options_;   // the skirmish options accepted last (set = false until then)
        std::vector<int32_t> skirmish_win_rows_;  // the win condition of each IDC_WIN_CONDITION_COMBO row
        std::vector<int32_t> game_type_rows_;    // IDC_GAME_TYPE_LIST rows -> game type (sorted by row text)
        // The map selected last [0 land, 1 space] ("" = none yet; legacy docs/re/UI.md 9.5 / 9.7: retail keeps one land key for types 2 and 4).
        std::string last_map_[2];
        std::vector<Rgba8> colour_palette_;   // the host palette read when the skirmish dialog opened
        int32_t slot_colour_[8] = {0, 1, 2, 3, 4, 5, 6, 7};  // colour index of each skirmish slot (default = the slot index)
    } skirmish_;

    struct Saves final : Screen {
        void fill_saves(FrontEnd& host, GuiDialog& d);
        void build_save_rows(FrontEnd& host, GuiDialog& d, int32_t selected, int32_t top);
        int32_t row_save(int32_t row) const;
        int32_t selected_save(const GuiDialog& d) const;
        bool toggle_save_group(FrontEnd& host, GuiDialog& d, int32_t row);
        void refresh_saves(FrontEnd& host);
        void set_eligibility(FrontEnd& host, SaveEligibilityStatus status);
        void apply_eligibility(GuiDialog& d, const SaveEligibilityStatus& status);
        void on_save_closed(FrontEnd& host);
        uint64_t dialog_instance() const { return dialog_instance_; }
        bool save_allowed() const { return save_state_ == SaveEligibility::Allowed; }
        void describe_request(GuiDialog& d) const;
        void confirm(FrontEnd& host, Question question, std::vector<MenuAction>& out) const;
        bool handles(std::string_view n) const override;
        void setup(FrontEnd& host, GuiDialog& d) override;
        void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) override;

        std::vector<SaveGameInfo> saves_;
        // [port: Gabriel] the saved games tree: one entry per list row, a save (index into saves_) or a group (save = -1, its
        // key path); the open groups' key paths (kept across refills).
        struct SaveRow {
            int32_t save = -1;
            std::string group;
        };
        std::vector<SaveRow> save_rows_;
        std::vector<std::string> saves_open_;
        std::string confirm_save_;  // the save an overwrite / delete confirmation is about
        SaveEligibility save_state_ = SaveEligibility::Allowed;
        uint64_t dialog_instance_ = 0;
        bool save_open_ = false;
    } saves_;

    struct Video final : Screen {
        void fill_video(FrontEnd& host, GuiDialog& d);
        void fill_advanced_video(FrontEnd& host, GuiDialog& d, const AdvancedVideoSettings& s);
        AdvancedVideoSettings read_advanced_video(FrontEnd& host, const GuiDialog& d) const;
        void show_confirm_countdown(FrontEnd& host, GuiDialog& d);
        void begin_resolution_confirm(FrontEnd& host, const VideoSettings& applied, int32_t previous_resolution, std::vector<MenuAction>& out);
        void end_resolution_confirm(FrontEnd& host, bool keep, std::vector<MenuAction>& out);
        void tick(FrontEnd& host, double time, std::vector<MenuAction>& out);
        void observe_actions(std::span<const MenuAction> actions);
        double remaining() const { return res_confirm_ ? std::max(0.0, res_deadline_ - now_) : 0.0; }
        bool handles(std::string_view n) const override;
        void setup(FrontEnd& host, GuiDialog& d) override;
        void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) override;

        bool video_status_stale_ = false;  // an ApplyVideo went out: re-read IDC_PORT_DISPLAY_INFO once the host has handled it
        bool res_confirm_ = false;  // t12: the confirmation dialog is open
        double res_deadline_ = 0.0, now_ = 0.0;
        int32_t res_shown_ = -1;    // seconds last written into the countdown line
        VideoSettings res_keep_, res_revert_;
    } video_;

    struct Keyboard final : Screen {
        void fill_port_controls(FrontEnd& host, GuiDialog& d, const CameraSettings& s);
        CameraSettings read_port_controls(FrontEnd& host, const GuiDialog& d) const;
        void fill_keyboard(FrontEnd& host, GuiDialog& d);
        void apply_keys(FrontEnd& host, std::vector<MenuAction>& out);
        void refill_keys(FrontEnd& host);
        void open(FrontEnd& host, bool controls);
        void capture(FrontEnd& host, const InputFrame& raw);
        void describe_conflict(FrontEnd& host, GuiDialog& d);
        void confirm(FrontEnd& host, bool accept);
        bool handles(std::string_view n) const override;
        void setup(FrontEnd& host, GuiDialog& d) override;
        void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) override;

        HotkeyTable keys_work_;  // keyboard dialogs edit a copy; Accept writes it back
        // a key the capture field took that another slot already uses waits for the "already in use" answer.
        int32_t rebind_slot_ = -1, rebind_other_ = -1;
        HotkeyBinding rebind_key_{};
    } keyboard_;

    struct Campaign final : Screen {
        void new_campaign(FrontEnd& host, std::vector<MenuAction>& out);
        void fill_campaign_select(FrontEnd& host, GuiDialog& d);
        void fill_custom_staging(FrontEnd& host, GuiDialog& d);
        const CampaignSetInfo* staged_set(const FrontEnd& host, const GuiDialog& d) const;
        // The selected set's campaign of the selected faction (0x479320); null when there is none.
        const CampaignChoice* staged_campaign(const FrontEnd& host, const GuiDialog& d) const;
        void update_staging_buttons(const FrontEnd& host, GuiDialog& d) const;
        void fill_tutorial_description(FrontEnd& host, GuiDialog& d);
        void fill_game_options(FrontEnd& host, GuiDialog& d, const GameOptionsSetup& o);
        GameOptionsSetup read_game_options(FrontEnd& host, const GuiDialog& d) const;
        void show_game_option_values(FrontEnd& host, GuiDialog& d) const;
        void show_hint(FrontEnd& host, GuiDialog& d, std::string_view control);
        bool handles(std::string_view n) const override;
        void setup(FrontEnd& host, GuiDialog& d) override;
        void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) override;

        GameOptionsSetup game_options_;  // the advanced options accepted last (set = false until then)
        TechSliderRange tech_range_;     // the open advanced dialog's tech slider range (custom staging selection)
        bool game_options_stored_ = false;  // the dialog was accepted once (it then shows game_options_)
        bool options_changed_ = false;      // the open advanced dialog's flag 0x20 (see GameOptionsSetup::set)
        bool tutorial_asked_ = false;  // #452: TEXT_SUGGEST_TUTORIAL was asked this run
        bool main_campaign_started_ = false;  // #452: IDD_MAIN_CAMPAIGN_DIALOG sent its StartCampaign (reset when it opens)
    } campaign_;

    struct Options final : Screen {
        void fill_audio(GuiDialog& d, const AudioVolumes& v);
        AudioVolumes read_audio(const GuiDialog& d) const;
        void fill_gameplay(GuiDialog& d, const GameplaySettings& g);
        GameplaySettings read_gameplay(FrontEnd& host, const GuiDialog& d) const;
        bool handles(std::string_view n) const override;
        void setup(FrontEnd& host, GuiDialog& d) override;
        void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) override;

        AudioVolumes audio_before_;
        GameplaySettings gameplay_before_;
    } options_;

    struct Mods final : Screen {
        void fill_mods(FrontEnd& host, GuiDialog& d);
        void show_mod_report(FrontEnd& host, GuiDialog& d);
        void set_mod_report(FrontEnd& host, std::string_view id, std::vector<std::u32string> lines);
        bool handles(std::string_view n) const override;
        void setup(FrontEnd& host, GuiDialog& d) override;
        void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) override;

        std::vector<ModPickerEntry> mods_;  // the picker's rows as opened
        std::string mod_selected_;
        bool mod_chosen_ = false;  // mod_selected_ names a row (set by the first fill; the base row's id is "")
        std::vector<std::pair<std::string, std::vector<std::u32string>>> mod_reports_;  // per id, in arrival order
    } mods_;

    struct Benchmark final : Screen {
        void fill_bench(FrontEnd& host, GuiDialog& d);
        void show_bench_results(FrontEnd& host, GuiDialog& d);
        void set_bench_results(FrontEnd& host, std::vector<std::u32string> lines);
        bool handles(std::string_view n) const override;
        void setup(FrontEnd& host, GuiDialog& d) override;
        void event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) override;

        std::vector<BenchMenuEntry> bench_rows_;     // #160: the benchmark screen's rows as opened
        int32_t bench_selected_ = 0;                 // the selected row (kept between openings)
        std::vector<std::u32string> bench_results_;  // set_bench_results
    } benchmark_;

    GuiManager* gui_ = nullptr;
    CampaignMenu menu_;
    MenuProviders p_;
    bool in_game_ = false;
};

}  // namespace alamo::ui
