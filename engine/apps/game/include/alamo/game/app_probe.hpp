// alamo_game host, what the smoke script (app_script.cpp, app_script_saveload.cpp) asks of the running game and does to
// it through one narrow interface instead of reaching into the App's members (#154). The App implements it
// (app_probe.cpp). The battle queries (in_battle ... control_group) are sim reads, in either sim-thread mode (#2071); the screen, dialog and HUD reads are
// the presentation state a player sees (the script clicks where the drawn HUD and dialogs are), never written into the
// sim except through the actions a player could take (HUD actions, menu actions, submit).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/game/attract_mode.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/battle_stats.hpp"
#include "alamo/ui/gui_info_screens.hpp"
#include "alamo/ui/gui_menus.hpp"
#include "alamo/ui/gui_screens.hpp"  // BattleEndInfo
#include "alamo/ui/hud_markers.hpp"
#include "alamo/ui/hud_panels.hpp"
#include "alamo/ui/input.hpp"
#include "alamo/ui/targeting.hpp"
#include "alamo/game/script_driver.hpp"
#include "alamo/game/screen_flow.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "alamo/ui/load_screen.hpp"
#include "alamo/ui/tactical_hud.hpp"

namespace alamo::terrain {
struct Terrain;
}
namespace alamo::sim {
class TacticalBattle;
}
namespace alamo::ui {
struct WorldPickTests;
class TacticalCameraController;
class GalacticCameraController;
}

namespace alamo_game_app {

// One unit of the running battle: the movement system's units, live in the tactical store.
struct ProbeUnit {
    alamo::objects::ObjectId id = alamo::objects::kNoObjectId;
    int32_t owner = -1;
    alamo::Vec3 position{};
    bool fights = false;  // the combat system has it
};

class AppProbe;
using ScriptControl = alamo::game::ScriptControl;
using SmokeDriver = alamo::game::ScriptDriver<AppProbe>;
using ScriptStep = SmokeDriver::Step;

struct SmokeOptions {
    const std::string& smoke;
    const std::string& png_dir;
    bool fleet_groups;
};

// Only the UI and snapshot fields used by smoke commands cross the host boundary.
struct ProbeUi {
    const alamo::ui::GuiManager& gui;
    const alamo::ui::FrontEnd& front;
    const alamo::ui::LoadScreen& load;
    const alamo::ui::GalacticHud& galactic_hud;
    const alamo::ui::TacticalHud& tactical_hud;
    const alamo::ui::ComponentTable& components;
    const alamo::ui::TextDatabase& text;
    const std::vector<alamo::ui::HudTypeInfo>& hud_types;
    const alamo::ui::HotkeyTable& hotkeys;
};

struct DrawnUnit {
    alamo::objects::ObjectId id;
    alamo::objects::TypeIndex type;
    int32_t owner;
    alamo::Vec3 position, facing;
    bool dying;
};

struct DrawnPlanet {
    alamo::objects::ObjectId id;
    alamo::objects::TypeIndex type;
    alamo::Vec3 position;
    bool fogged;
    bool own_fleet;  // one of the local player's fleets orbits it
};

struct ProbeDrawStats {
    uint32_t draws, pending_pipeline, translation_pending;
};

struct ProbeBattleStats {
    uint32_t corpses, lasers_peak, model_projectiles_peak;
    uint64_t decals;
};

class AppProbe {
public:
    virtual ~AppProbe() = default;

    // ---- the battle (sim reads) ----
    // A battle is running (the session has a tactical battle).
    virtual bool in_battle() const = 0;
    // The battle's movement system has the unit (false without a battle).
    virtual bool unit_moves(alamo::objects::ObjectId id) const = 0;
    // The battle's combat system has the unit (false without a battle).
    virtual bool unit_fights(alamo::objects::ObjectId id) const = 0;
    // Players a and b are enemies in the battle's combat rules (false without a battle).
    virtual bool hostile(int32_t a, int32_t b) const = 0;
    // The battle's movable units, ascending id, live only; empty without a battle.
    virtual std::vector<ProbeUnit> battle_units() const = 0;
    // The battle's counters (shots, hits, deaths, ...); nullopt without a battle.
    virtual std::optional<alamo::sim::BattleStats> battle_stats() const = 0;
    // The local player's battle orders so far: routed, rejected, moves, ...
    virtual alamo::game::BattleOrderStats order_stats() const = 0;
    // The local player's selection as the sim has it (selection() below is the App's).
    virtual std::vector<alamo::objects::ObjectId> sim_selection() const = 0;
    // The local player's control group 0..9, ascending id.
    virtual std::vector<alamo::objects::ObjectId> control_group(uint8_t group) const = 0;

    // ---- the script's own bookkeeping ----
    virtual ScriptControl& control() = 0;
    virtual uint64_t frames() const = 0;  // frames presented so far
    virtual double now_s() const = 0;     // wall seconds since start (the presentation clock)

    // ---- screen and dialogs ----
    virtual bool story_open() const = 0;
    virtual void close_story() = 0;
    virtual Screen screen() const = 0;
    virtual ProbeUi ui() const = 0;  // the dialogs, HUDs, text and the HUD type table as drawn
    // Scrolls list `control` of the open dialog `dialog` so row `row` is visible (false: no such dialog).
    virtual bool scroll_list_to(const std::string& dialog, const std::string& control, int32_t row) = 0;
    // Sets the selected row of list / combo `control` of the open dialog `dialog` (no click; false: no such control).
    virtual bool set_selected_row(const std::string& dialog, const std::string& control, int32_t row) = 0;
    virtual bool menu_paused() const = 0;       // the pause menu holds the session
    virtual bool menu_dialog_open() const = 0;  // the in-game menu or one of its option / save / load / quit dialogs
    virtual bool choice_open() const = 0;       // the galactic battle choice (fight / retreat / auto-resolve) is shown
    virtual bool battle_end_open() const = 0;   // the battle-end screen holds the ticks
    virtual bool story_summary_open() const = 0;
    virtual bool summary_auto_open() const = 0;  // the story summary opened by itself
    virtual bool campaign_over() const = 0;
    virtual const alamo::ui::InfoScreens& info() const = 0;            // holocron / droid log / summaries
    virtual const alamo::ui::EncyclopediaPanel& encyclopedia() const = 0;
    virtual uint64_t encyclopedia_shown() const = 0;                   // encyclopedia pop-ups shown so far
    virtual const std::vector<alamo::ui::GalacticScreenText>& screen_text() const = 0;  // this frame's galactic text feed
    virtual alamo::game::StoryPresenter& story_presenter() = 0;                         // the story's text lines, on any screen
    virtual size_t display_mode_count() const = 0;
    virtual uint64_t holocron_updates() const = 0;
    virtual size_t holocron_chapters() const = 0;  // story chapters the holocron lists
    virtual bool market_open() const = 0;          // the black market panel
    // Front-end and info-screen actions, as their buttons do them.
    virtual void menu_action(const alamo::ui::MenuAction& action) = 0;
#ifdef ALAMO_DEV_TOOLS
    virtual bool ab_start_session(const alamo::game::SessionChoice& choice, const std::string& environment) = 0;
    virtual bool ab_load_save(const std::string& path) = 0;
    virtual bool ab_console(const std::string& command) = 0;
#endif
    virtual bool show_battle_end(const alamo::ui::BattleEndInfo& info) = 0;  // false: the dialog is missing
    virtual void open_holocron(alamo::ui::InfoPage page) = 0;
    virtual void open_story_summary() = 0;
    virtual void show_campaign_end(bool victory) = 0;
    virtual void quit() = 0;  // the session ends and the app quits (ScreenEvent::Quit)

    // ---- HUD and orders ----
    virtual const std::vector<alamo::ui::HudUnit>& hud_units() const = 0;  // the tactical HUD's units of the last build
    virtual void hud_actions(const std::vector<alamo::ui::HudAction>& acts) = 0;  // as the HUD's buttons do them
    virtual uint32_t hover_ship() const = 0;          // the hovered ship (reticle owner), 0 none
    virtual int32_t hover_component() const = 0;     // the routed input's hovered HUD component
    virtual int32_t mouse_x() const = 0;
    virtual int32_t mouse_y() const = 0;
    virtual const alamo::ui::TargetingController& targeting() const = 0;  // the targeted-ability pick
    virtual const std::vector<uint32_t>& selection() const = 0;           // the local player's selection
    virtual void clear_selection() = 0;
    virtual void submit_command(alamo::commands::EventData ev) = 0;  // a command from the local player (voice reply on)
    virtual const alamo::ui::BuyUnitsState& buy() const = 0;           // the skirmish buy screen
    virtual const std::map<std::string, uint32_t>& bought() const = 0;  // type -> count (skirmish purchases)
    virtual uint64_t refused() const = 0;                               // commands the session refused
    virtual uint64_t reinforce_drops() const = 0;
    virtual bool reinforce_available(alamo::objects::ObjectId galactic_id) const = 0;
    virtual const std::vector<alamo::ui::HudWaypointLine>& waypoints() const = 0;  // the selection's path lines
    virtual const std::vector<alamo::ui::HudOrderQueue>& queues() const = 0;

    // ---- views and cameras (what is drawn: the script aims its clicks at the drawn frame) ----
    virtual uint32_t width() const = 0;  // the render target size
    virtual uint32_t height() const = 0;
    virtual bool battle_active() const = 0;
    virtual bool space() const = 0;
    virtual const alamo::terrain::Terrain* land_terrain() const = 0;
    virtual std::vector<DrawnUnit> drawn_units() const = 0;
    virtual ProbeBattleStats battle_draw_stats() const = 0;
    virtual alamo::ui::CameraParams battle_params() const = 0;
    virtual alamo::ui::TacticalCameraController& battle_camera() = 0;
    virtual alamo::ui::CameraParams galactic_params() const = 0;
    virtual std::vector<alamo::ui::PickSphere> pick_items() const = 0;
    virtual bool galactic_settled() const = 0;
    virtual std::vector<DrawnPlanet> drawn_planets() const = 0;
    virtual std::optional<alamo::Vec3> moving_fleet() const = 0;
    virtual alamo::ui::GalacticCameraController& galactic_camera() = 0;
    virtual ProbeDrawStats draw_stats() const = 0;
    virtual bool present_settled() const = 0;  // models, textures and pipelines of the shown frame are all in
    virtual const alamo::ui::WorldPickTests* world_pick_tests() = 0;  // the tactical world pick's tests (null: no battle)
    virtual bool full_movie_shown() const = 0;  // the full-screen movie slot has a frame
    virtual uint32_t selected_planet() const = 0;  // galactic planet selection (object id, 0 = none)
    virtual void select_planet(uint32_t planet) = 0;
    virtual uint32_t preview_planet() const = 0;  // the planet a panel preview shows (0 = none)
    virtual void set_preview_planet(uint32_t planet) = 0;
    virtual uint32_t panel_preview() const = 0;  // the special panel previewed on it (0 = none)
    virtual void set_panel_preview(uint32_t panel) = 0;

    // ---- session, data and saves ----
    virtual const alamo::game::GameSession* session() const = 0;  // null: no session
    // #2046: --smoke dedicated. The session runs on the dedicated sim thread (session() is null then), its last
    // published tick, and the pause it reports back (either mode).
    virtual bool dedicated_live() const = 0;
    virtual uint64_t live_tick() const = 0;
    virtual uint64_t game_clock() const = 0;  // the frame of the battle, or of the galaxy, which a pause stops (either mode)
    virtual bool sim_paused() const = 0;
    // These two run on the live session, which only inline play may touch: null / "" on the dedicated sim thread.
    virtual const alamo::CrcRegistry* crc_registry() = 0;  // the session's per-tick CRC systems (null: no session)
    virtual std::string check_save() = 0;                       // the session's save refusal ("" = it can be saved)
    virtual int32_t local_player() const = 0;
    virtual const alamo::sim::TacticalBattle* battle() const = 0;  // null without a battle
    virtual const alamo::game::GameData& data() const = 0;
    virtual SmokeOptions options() const = 0;
    virtual const std::string& saves_dir() const = 0;
    virtual uint64_t saves_written() const = 0;
    virtual uint64_t saves_loaded() const = 0;
    virtual const std::string& loaded_save() const = 0;  // the file the current session was loaded from ("" = a new game)
    virtual const alamo::game::SkirmishMapCatalog* skirmish_catalog() const = 0;  // null before the menus are set up
    virtual bool skirmish_ended() const = 0;
    virtual const std::u32string& battle_place() const = 0;  // the running battle's localized place
    virtual uint64_t auto_results() const = 0;              // auto-resolve results shown

    // ---- the attract demo ----
    virtual bool demo_session() const = 0;  // the running session is the attract demo
    virtual bool attract_running() const = 0;
    virtual alamo::game::AttractController::Request attract_menu_opened(double now, bool force) = 0;
    virtual bool start_attract_map() = 0;
    virtual void stop_attract() = 0;
    virtual const alamo::game::DemoCamStats& demo_stats() const = 0;
    virtual void reset_demo_stats() = 0;
    virtual void cut_demo_shot() = 0;  // the next demo camera frame cuts to the next unit
    virtual bool demo_side_view() const = 0;

    // ---- window ----
    // What the app does when another application takes the focus (WM_ACTIVATEAPP off: cursor lock, router, camera drags
    // dropped), for the camera playtest's focus loss mid-orbit (#1181). The window itself keeps its state.
    virtual void lose_focus_for_test() = 0;
    virtual bool battle_cam_active() const = 0;  // the battle cam (Movie Mode / Cinematic View) runs
};

}  // namespace alamo_game_app
