// P4 load screens (legacy docs/re/UI.md §5): the battle / mission load dialogs while the LoadThread runs.
//   1. open(): picks IDD_LAND_BATTLE_LOAD_DIALOG / IDD_SPACE_BATTLE_LOAD_DIALOG / IDD_SKIRMISH_BATTLE_LOAD_DIALOG /
//      IDD_LAND_MISSION_LOAD_DIALOG / IDD_SPACE_MISSION_LOAD_DIALOG, fills planet name, terrain / weather / natives texts
//      and icons and the historical-reference list; IDC_BEGIN_BUTTON is HIDDEN; the host stops the sim (FS +0x34,
//      MAIN_LOOP §2.4) and starts its load worker;
//   2. every frame update() polls the progress callback into IDC_PROGRESS_SOLO - IDC_STATIC_LOADING shows
//      TEXT_SAVELOAD_LOADING_MSG;
//   3. done: progress full; Begin is SHOWN and FOCUSED and GUI_Text_Hint_SFX plays (the GuiManager's SFX hook); the player
//      clicks TEXT_BUTTON_BEGIN (or Enter / Space) -> LoadScreenEvent::Begin.
// Music: the host plays GameConstants Music_Event_Battle_Load_Screen while it is open (kLoadScreenMusicConstant).
// [port]: the multiplayer per-player bars and name rows (IDC_PROGRESS0..8, IDC_PLAYER_NAME_0..8) are always hidden
// (docs/DECISIONS.md "Multiplayer code removed"); planet / weather / native icons go through GuiDialog::set_image (atlas or image pages); the dialog
// opens over a black backdrop (the scene loading behind it stays hidden) and a terrain / weather / population caption with
// no text is hidden with its label; the lists are narrowed to the art's left panel (kPlanetListWidth).
#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/ui/gui_dialog.hpp"

namespace alamo::ui {

inline constexpr const char* kLoadScreenMusicConstant = "Music_Event_Battle_Load_Screen";
inline constexpr const char* kLoadScreenReadySfx = "GUI_Text_Hint_SFX";

enum class LoadScreenKind : uint8_t { LandBattle, SpaceBattle, Skirmish, LandMission, SpaceMission };
const char* load_screen_dialog(LoadScreenKind k);
// True for any of the five load dialogs (case-insensitive). They have no cancel: Esc on one is ignored (#1104).
bool is_load_screen_dialog(std::string_view dialog);
// legacy docs/re/UI.md §5.1 "Which dialog": a battle that names its own map opens the Mission pair: a SET_TACTICAL_MAP
// override (0x8d930), a LINK_TACTICAL story battle (0x28f590 calls 0x8dc40 with its map) and a save taken in the battle.
bool mission_load_screen(bool story_map, bool linked, bool from_save, std::string_view map);
// The Mission pair's text ids (0x8f6c0 [H]): "MT" (title) or "MB" (briefing) before the map's name, upper case, without .TED.
std::string mission_text_id(std::string_view prefix, std::string_view map);
// The dialog of a battle: a mission the Mission pair (a skirmish save too: retail's load path clears the skirmish flag), a
// skirmish start the Skirmish dialog, every other battle the Battle pair; land or space by the battle's kind.
LoadScreenKind battle_load_screen(bool mission, bool skirmish, bool space);

// #2176 (0x8f6c0 [H]): the load screen's IDC_WEATHER_ICON is the planet's Encyclopedia_Weather_Icon. Only a name that
// contains "i_pa" has its first four letters replaced by "load" (IDD_PLANET_INFO replaces them in every name).
std::string load_screen_weather_icon(std::string_view encyclopedia_weather_icon);

struct LoadScreenInfo {
    std::u32string planet_name;
    // #1040 (the fill 0x8f6c0 [H]): IDC_STATIC_PLANET_NAME is "%s %s" of this prefix and planet_name. The host passes
    // TEXT_PREPARE_FOR_LAND_BATTLE / TEXT_PREPARE_FOR_SPACE_BATTLE by the battle's mode, or "" for a mission load (the name
    // alone then [port: retail's "%s %s" leaves a leading space]). No title without a displayable name.
    std::u32string title_prefix;
    // #1149 (the fill 0x8f6c0 [H]): the title's colour. Retail starts from white and, with a battle planet (0x8d930's
    // conflict planet; none for a skirmish), takes the faction colour +0xb8..+0xc4 (<Display_Font_Color>) of the planet
    // owner's (+0x58) player. The host passes that colour; white otherwise.
    Rgba8 title_color{255, 255, 255, 255};
    std::u32string terrain, weather, natives;       // texts (already localised)
    std::u32string wildlife;                        // Describe_Wildlife (#726), on IDC_STATIC_WILDLIFE when the dialog has it
    std::string planet_icon, planet_overlay, weather_icon, map_icon, native_icon;  // textures ("" = hidden; overlay "" = load_overlay.tga)
    std::vector<std::u32string> tactical, advantages, history;  // the planet text lists (paragraphs, wrapped to the list)
    std::u32string mission_title;               // the Mission pair's IDC_MISSION_STATIC
    std::vector<std::u32string> mission_brief;  // and IDC_MISSION_LIST
    bool begin_button = true;  // single player / game type 3: wait for Begin; false: close as soon as loaded
    // The fill 0x8f6c0 returns at once without a battle planet (a skirmish map that names none): the title, captions,
    // pictures and lists keep the dialog's own rc text and images. false = no planet.
    bool place = true;
};

struct LoadScreenEvent {
    enum class Kind : uint8_t { Ready, Begin } kind = Kind::Ready;
};

class LoadScreen {
public:
    // Opens the dialog (modal) and fills it. False when the script has no such dialog.
    bool open(GuiManager& gui, LoadScreenKind kind, const LoadScreenInfo& info);
    void close();
    bool is_open() const { return gui_ != nullptr; }
    // Progress 0..1 of the local load (single player) - polled every update.
    void set_progress_source(std::function<float()> f) { progress_ = std::move(f); }
    // Polls progress; consumes this frame's GUI events (Begin click). Ready is posted once when loading completes,
    // Begin when the player starts (or at once without a Begin button); the dialog closes on Begin.
    void update(std::span<const GuiEvent> events, std::vector<LoadScreenEvent>& out);
    bool loading() const { return is_open() && !ready_; }
    bool ready() const { return ready_; }
    float progress() const { return local_; }
    const std::string& dialog() const { return dialog_; }

private:
    static GuiDialog* open_dialog(GuiManager& gui, std::string_view name);
    void fill(GuiDialog& d);  // the texts, icons, lists and bars from info_ / ready_

    GuiManager* gui_ = nullptr;
    std::string dialog_;
    std::function<float()> progress_;
    LoadScreenInfo info_;
    float local_ = 0.0f;
    bool ready_ = false;
};

}  // namespace alamo::ui
