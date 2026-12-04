// #803 OI host (alamo_game): the one consumer of the HUD actions (ui::HudAction, hud_action.hpp). plan_hud_action maps
// one action, in the host's state, to the commands it sends and the host requests the app executes (camera, dialogs,
// sounds, toggles of the app's own pick modes). Presentation and command submission only: nothing here writes the sim.
//
// The gates that need only the context are applied here (the screen, the story lock, an empty selection, a panel
// preview); the ones that read the app's own state (an open dialog, a pick cooldown, the reinforcement gate's sounds)
// stay with the request's executor.
// Needs engine/ui's alamo_ui_hud (ALAMO_GAME_HAVE_CONTROLS).
#pragma once
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/ui/hud_action.hpp"
#include "alamo/ui/orders.hpp"

namespace alamo::galactic {
class GalacticSim;
}

namespace alamo::game {

struct HudActionContext {
    bool battle = false;            // the battle screen
    bool galactic = false;          // the galactic screen
    bool space = false;             // a space battle
    bool view_active = false;       // the battle view shows a battle
    bool controls_locked = false;   // story LOCK_CONTROLS / Lua Lock_Controls
    bool galactic_camera_locked = false;  // the story's SCROLL_LOCK or its presentation lock (the galactic radar jump)
    bool session = false;           // a game session runs
    bool pause_requested = false;
    bool panel_preview = false;     // the smoke's preview panel: its answers send nothing
    int32_t local_player = -1;
    std::span<const uint32_t> selection;  // the synced selection
    std::span<const HudObject> objects;   // the drawn tactical objects (ascending id)
    const sim::TacticalBattle* tactical = nullptr;
    const galactic::GalacticSim* galaxy = nullptr;
};

// What the app does besides sending the commands.
namespace host_req {
struct SetSelection {  // the local (unsynced) selection, e.g. a galactic fleet
    std::vector<uint32_t> ids;
};
struct SelectPlanet {  // the galactic selected planet (and no fleet selection)
    uint32_t planet = 0;
};
struct OpenRename {
    uint32_t object = 0;
    bool fleet = false;
};
struct AnswerBattle {
    bool auto_resolve = false;
};
struct TogglePause {};
struct CameraLook {  // set the camera's look point (x, y, 0): galactic or battle camera
    bool galactic = false;
    float x = 0.0f, y = 0.0f;
};
struct CameraJump {  // jump the battle camera to a point
    Vec3 at{};
};
struct OpenPlanetInfo {
    uint32_t planet = 0;
};
struct BeginReinforcement {
    uint32_t reserve = 0;
};
struct BeginTargeting {  // TargetingController::begin with the action
    ui::hud_act::BeginAbilityTargeting targeting;
};
struct BuildRefused {};  // GUI negative feedback
struct OpenFleetGroupRename {
    uint16_t group = 0;
    std::string name;
};
struct SelectWing {
    size_t wing = 0;
    bool add = false, centre_only = false;
};
struct ToggleFleetCohesion {};  // [port: Gabriel] #157 the fleet cohesion line clicked: as the O hotkey
struct ZoomPlanet {};  // the hero bar's galactic double click: zoom into the selected planet, or out
struct ClosePanel {
    std::string shell;
};
struct OpenPauseMenu {};
struct MoveToggle {
    ui::MoveToggle toggle = ui::MoveToggle::Attack;
    bool exclusive = false;
};
struct ToggleReinforcementList {};
struct MovieModeButton {};
struct BeaconButton {};
struct OpenDroidLog {};
struct BombingToggle {};
struct BombardToggle {};
struct TswPress {};
struct SpaceWeaponToggle {};
struct TogglePlanetMap {};
struct BackOrZoomOut {  // back_button / b_zoom_adv_map: close the planet map, else (zoom) zoom out
    bool zoom = false;
};
// #1048 (HUD_GAPS §10.1 / GALACTIC_PLANET_MAP §8 [H]), after a galactic radar click's selection and camera jump: in the planet
// close-up the close-up moves to the (newly) selected planet at once (0x448c20 is an instant jump [H]; [port] the zoomed camera
// is anchored on its planet, so the host re-anchors it); an open planet map is left and entered again (0x3ce970, 0x3c5fc0) so
// it shows that planet, subject to the §1.1 open rules (a refused open leaves the close-up); closed maps stay closed.
struct RadarClickDone {};
struct OpenStorySummary {};
struct ToggleFastForward {};
struct ActivateSpecialFleet {
    uint32_t fleet = 0, planet = 0;
};
struct BuyBlackMarket {
    uint32_t item = 0;
};
struct Sabotage {
    uint32_t target = 0;
};
struct Hack {};
struct Corrupt {
    int8_t type = 0;
};
}  // namespace host_req

using HostRequest =
    std::variant<host_req::SetSelection, host_req::SelectPlanet, host_req::OpenRename, host_req::AnswerBattle, host_req::TogglePause,
                 host_req::CameraLook, host_req::CameraJump, host_req::OpenPlanetInfo, host_req::BeginReinforcement,
                 host_req::BeginTargeting, host_req::BuildRefused, host_req::OpenFleetGroupRename, host_req::SelectWing,
                 host_req::ZoomPlanet, host_req::ClosePanel, host_req::OpenPauseMenu, host_req::MoveToggle,
                 host_req::ToggleReinforcementList, host_req::MovieModeButton, host_req::BeaconButton, host_req::OpenDroidLog,
                 host_req::BombingToggle, host_req::BombardToggle, host_req::TswPress, host_req::SpaceWeaponToggle,
                 host_req::TogglePlanetMap, host_req::BackOrZoomOut, host_req::OpenStorySummary, host_req::ToggleFastForward,
                 host_req::ActivateSpecialFleet, host_req::BuyBlackMarket, host_req::Sabotage, host_req::Hack, host_req::Corrupt,
                 host_req::RadarClickDone, host_req::ToggleFleetCohesion>;

struct PlannedCommand {
    commands::EventData event;
    bool voice = true;  // App::submit's unit response (fleet group orders have none)
};

struct HudActionPlan {
    std::vector<PlannedCommand> commands;  // sent first, in order
    std::vector<HostRequest> requests;     // then executed, in order
};

HudActionPlan plan_hud_action(const ui::HudAction& a, const HudActionContext& c);

// #645 [port] fleet groups on: the reinforcement pad's right-click choice after the reserve's current one (the
// galactic-fleet rule, each of the local player's groups in creation order, no group), as an AssignReserve order;
// nothing without fleet groups.
std::optional<commands::EventData> next_reserve_group_order(const sim::TacticalBattle& b, int32_t local_player, uint32_t reserve);

}  // namespace alamo::game
#endif
