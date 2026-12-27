// #803 HUD actions: a request a HUD (tactical, galactic, the P4 panels) cannot turn into a command by itself. Each kind
// is its own struct with only its own fields; HudAction holds one of them, plus the component that was clicked.
// The host turns them into commands and host requests in one place (alamo_game_core game::plan_hud_action).
//
// A command-bar button with no kind of its own is a ButtonPress carrying a CommandButton, which the HUD resolves from
// the component name once (command_button_of); the host never compares component names.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include "alamo/ui/input.hpp"

namespace alamo::ui {

// The command-bar / game buttons the host acts on (component names in the comments). Other = any other component.
enum class CommandButton : uint8_t {
    Other,
    OptionsMenu,         // b_option_t / b_option_g: the in-game menu
    AttackToggle,        // c_button00 (#430 0x347360)
    AttackMoveToggle,    // c_button01
    MoveToggle,          // c_button02 (#430 0x347420)
    WaypointToggle,      // c_button03
    Stop,                // c_button04: full stop
    GuardToggle,         // c_button05
    Reinforcement,       // b_reinforcement (#463)
    MovieMode,           // b_camera_t (#462)
    Beacon,              // b_special_weapon2 / b_beacon_t (TEXT_PLACE_BEACON)
    DroidHelp,           // b_droid_help_tactical
    SpecialWeapon,       // b_special_weapon: land bombing run / space special weapon
    Bombard,             // pb_switch (#717)
    DeathStar,           // deathstar_switch (#718)
    AdvancedPlanetary,   // advanced_planetary: the planet map
    BackButton,          // back_button
    ZoomAdvMap,          // b_zoom_adv_map
    StoryArc,            // b_story_arc_g: the story summary
    Objectives,          // b_story_arc_t: shows or hides the objectives box
    FastForward,         // b_fast_forward / b_fast_forward_t
};
// The button a component name stands for (the c_ / b_ tactical names and the switches in any case, the galactic and
// menu names exact, as the host compared them before #803).
CommandButton command_button_of(std::string_view component_name);

// The speed indicator and click dispatch must recognise the same command-bar components.
inline bool is_fast_forward_button(std::string_view name) {
    return name == "b_fast_forward" || name == "b_fast_forward_t";
}

namespace hud_act {
struct ButtonPress {  // a game button (CommandButton)
    CommandButton id = CommandButton::Other;
    Button button = Button::Left;
    bool shift = false, ctrl = false;
};
struct BeginAbilityTargeting {  // targeted ability chosen: the target is the next world click (TargetingController)
    uint8_t ability_type = 0;
    int32_t target_kind = -1;    // TargetKind, -1 = by the ability type
    std::vector<uint32_t> users;
    bool queued = false;         // [port: Gabriel] issued with the queue modifier
};
struct BeginReinforcement {  // reinforcement chosen: the drop point is picked in the world (reinforce_event)
    uint32_t reserve = 0;
};
struct RadarCameraJump {  // look at world (x, y)
    float x = 0.0f, y = 0.0f;
    uint32_t planet = 0;  // #1048: the galactic planet whose g_radar_blip was clicked (object id; 0 = none)
};
struct GalacticSelect {  // fleet / land-force pad clicked: the objects to select
    std::vector<uint32_t> ids;
    Button button = Button::Left;
    bool shift = false, ctrl = false;
};
struct PlanetInfo {  // planet_info / Planet name clicked
    uint32_t planet = 0;
};
struct HeroSelect {  // hero roster slot (tactical single click): select the hero
    uint32_t hero = 0;
};
struct SabotageTarget {
    uint32_t target = 0;
    uint32_t planet = 0;
};
struct CorruptionChoice {
    uint32_t planet = 0;
    int32_t type = -1;  // corruption type
};
struct PanelClose {  // *_close button / right click
    std::string shell;  // the panel's shell component
};
struct HackConfirm {
    uint32_t target = 0;
    uint32_t planet = 0;
};
struct BlackMarketBuy {
    uint32_t item = 0;
    int32_t row = -1;
    uint32_t planet = 0;
};
struct ResumeGame {};         // "Resume Game" on the Game Paused banner
struct BattleBegin {};        // "Begin" on the battle-pending prompt
struct BattleAutoResolve {};  // "Auto-Resolve"
struct HeroFocusPlanet {      // galactic single click: centre on the hero's planet and select it
    uint32_t hero = 0;
    uint32_t planet = 0;
};
struct HeroZoomPlanet {  // galactic double click: zoom into / out of the planet
    uint32_t hero = 0;
    uint32_t planet = 0;
};
struct HeroSelectGroup {  // tactical double click: the container (0 = every own object of the hero's type), then centre
    uint32_t hero = 0;
    uint32_t container = 0;
};
struct TacticalBuy {  // Build_NN left click on an enabled option: Production {type_index, location = builder}
    uint32_t builder = 0;
    uint16_t type_index = 0;
    bool shift = false;
};
struct TacticalCancel {  // tqueueNN left click: Production {type_index, location, cancel, queue, index}
    uint32_t location = 0;
    uint16_t type_index = 0;
    uint8_t queue = 0, index = 0;
};
struct BuildRefused {  // a left click on a greyed galactic build pad: GUI negative feedback, no command
    int32_t block = 0;  // GalacticBuildOption::Block
    uint32_t type_index = 0;
};
struct Rename {  // [port: Gabriel] a double click on an own galactic organiser pad: the rename prompt
    uint32_t object = 0;  // the fleet object (header) or the pad's unit
    bool fleet = false;
};
struct WingSelect {  // [port: Gabriel] a squadron wing button
    int32_t wing = -1;
    std::vector<uint32_t> ids{};
    bool shift = false;  // add to the selection
    bool ctrl = false;   // centre the camera only
};
struct FleetGroupRename {  // [port: Gabriel] (#176) a right click on a fleet group's header tab
    uint16_t group = 0;
    std::string name;  // UTF-8
};
struct FleetCohesionToggle {};  // [port: Gabriel] #157 a left click on the space battle's fleet cohesion line (as O)
struct FleetAbilityDrop {  // #455: a fleet dropped on its own planet's g_special_ability row: SpecialAbility kind 1 there
    uint32_t fleet = 0;
    uint32_t planet = 0;
};
}  // namespace hud_act

struct HudAction {
    // The variant's alternatives in Kind order.
    enum class Kind : uint8_t {
        Button,
        BeginAbilityTargeting,
        BeginReinforcement,
        RadarCameraJump,
        GalacticSelect,
        PlanetInfo,
        HeroSelect,
        SabotageTarget,
        CorruptionChoice,
        PanelClose,
        HackConfirm,
        BlackMarketBuy,
        ResumeGame,
        BattleBegin,
        BattleAutoResolve,
        HeroFocusPlanet,
        HeroZoomPlanet,
        HeroSelectGroup,
        TacticalBuy,
        TacticalCancel,
        BuildRefused,
        Rename,
        WingSelect,
        FleetGroupRename,
        FleetAbilityDrop,
        FleetCohesionToggle,
    };
    using Data = std::variant<hud_act::ButtonPress, hud_act::BeginAbilityTargeting, hud_act::BeginReinforcement,
                              hud_act::RadarCameraJump, hud_act::GalacticSelect, hud_act::PlanetInfo,
                              hud_act::HeroSelect, hud_act::SabotageTarget, hud_act::CorruptionChoice, hud_act::PanelClose,
                              hud_act::HackConfirm, hud_act::BlackMarketBuy, hud_act::ResumeGame, hud_act::BattleBegin,
                              hud_act::BattleAutoResolve, hud_act::HeroFocusPlanet, hud_act::HeroZoomPlanet,
                              hud_act::HeroSelectGroup, hud_act::TacticalBuy, hud_act::TacticalCancel, hud_act::BuildRefused,
                              hud_act::Rename, hud_act::WingSelect, hud_act::FleetGroupRename,
                              hud_act::FleetAbilityDrop, hud_act::FleetCohesionToggle>;

    HudAction() = default;
    template <class T>
        requires(!std::is_same_v<std::remove_cvref_t<T>, HudAction> && std::is_constructible_v<Data, T>)
    HudAction(T data, int32_t component_ = -1, std::string component_name_ = {})
        : data(std::move(data)), component(component_), component_name(std::move(component_name_)) {}

    Data data;
    int32_t component = -1;      // the component clicked (-1: none, e.g. a hotkey or a script)
    std::string component_name;  // its CommandBarComponents name ("" none): the click sound's and the logs' source

    Kind kind() const { return static_cast<Kind>(data.index()); }
    template <class T>
    const T* as() const {
        return std::get_if<T>(&data);
    }
    template <class T>
    T* as() {
        return std::get_if<T>(&data);
    }
};

}  // namespace alamo::ui
