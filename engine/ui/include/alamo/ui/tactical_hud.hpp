// P2 tactical HUD (legacy docs/re/UI.md §1, §2): owns the canvas, the CommandBarComponents-driven layout, the
// world-space layer (hud_world.hpp), the selected-unit panel (s_select_NN / s_health_NN / s_shield_NN), the
// ability buttons (special_button_NN + special_border_NN), the tactical build queue (tqueueNN), the land
// reinforcement pad (r_RRCC), the command / game buttons, tooltips, the radar, order feedback (waypoint lines,
// move acknowledgements, hard-point reticles), the top-bar credits text, the HUD hit boxes and the HUD actions.
// Each frame:
//   resize(w, h) on a resolution change (canvas + three ortho cameras rebuilt, fonts re-rasterised);
//   route input with InputRouter (hud_input.hpp) using hit_test() as RouteHooks::hud_hit, then
//   update_input(routed, ...) -> commands::EventData (Select / SetUnitAbilityMode / SetAbilityAutofire /
//   Production cancel / Retreat / MoveToPosition) + HudAction host requests (targeting modes, camera jumps,
//   menu buttons); then
//   build(frame, units, types) -> draw_list() (13 layers) + selection_blobs() (3D selection circles).
// Read-only towards the sim: selection / health / abilities / queues come in as copies or through the
// HudProviders callbacks (until the S9 ability state lands); actions leave as commands.
//
// Shells (stage 2): load the .alo shells with ShellSet (hud_shell.hpp), apply() them to layout(), set
// TacticalHudFrame::shells_loaded and draw them with alamo_ui_draw ShellDrawer at the ShellModels step. Without
// them a [port] 2D frame stands in for the radar and the command bar and components sit at the [port]
// fallback positions (apply_tactical_fallback_layout).
#pragma once
#include <cstdint>
#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/fleet_group.hpp"  // [port] fleet group tab buttons (#177)
#include "alamo/ui/hud_action.hpp"
#include "alamo/ui/command_bar.hpp"
#include "alamo/ui/hud_canvas.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/ui/hud_markers.hpp"
#include "alamo/ui/hud_radar.hpp"
#include "alamo/ui/hud_world.hpp"
#include "alamo/ui/object_tooltip.hpp"
#include "alamo/ui/orders.hpp"
#include "alamo/ui/upgrade_sidebar.hpp"

namespace alamo::ui {

class FontCache;

struct SelectedGroup {
    uint32_t type = 0;
    std::vector<uint32_t> ids{};  // ascending
    float health = 1.0f;        // mean health fraction
    float shield = -1.0f;       // mean shield fraction (< 0: none)
    uint16_t fleet = 0;         // [port] fleet group id of the units (0: none)
    bool overflow = false;      // [port] the "+N" entry: every unit past the bar's last slot (type unused)
    std::u32string name{};      // [port] #157 the units' own name (HudUnit::name; "" = the type's unnamed units)
    uint32_t cards = 1;         // units, squadrons or squads this entry stands for; 0: a blank slot
};
// Selected units grouped by type, groups ordered by their lowest id [port], at most `max_groups`. [port] #157: units
// with a name (HudUnit::name) group by type and name, so a named ship has its own portrait.
std::vector<SelectedGroup> group_selection(std::span<const HudUnit> units, size_t max_groups = 48);

// [port: Gabriel] Fleet groups (docs/DECISIONS.md "Fleet groups"): one of the local
// player's groups, host feed per frame while fleet groups are on (#174).
struct HudFleetGroup {
    uint16_t id = 0;                // shown as the group's number
    std::u32string name;            // "" = unnamed
    bool locked = false;
    std::vector<uint32_t> members;  // every member, ascending (selected or not)
};
// #179: one member's destination slot of a locked group move being aimed (host feed: TacticalBattle::fleet_move_preview).
struct HudFleetGoal {
    uint32_t id = 0;  // the member
    float x = 0.0f, y = 0.0f;
};
inline constexpr int32_t kFleetTabHitBase = 0x41000000;  // hit-box ids of the group header tabs (index into the runs)
// #177: a tab's Merge button (on the oldest tab when the selection spans two or more groups; sends FleetGroupOp::Merge)
// and Split button (on a tab whose group is only partly selected; sends FleetGroupOp::Create of the selection).
inline constexpr int32_t kFleetMergeHitBase = 0x42000000, kFleetSplitHitBase = 0x43000000;
// [port: Gabriel, 2026-11-22, #172] The selected-unit bar with fleet groups: each group's selected members by type
// (groups in feed order, types by their lowest id), then the ungrouped selected units by type. With more entries than
// `slots`, the entries from the last slot on fold into one overflow entry ("+N", every unit not shown).
std::vector<SelectedGroup> group_selection_fleets(std::span<const HudUnit> units, std::span<const HudFleetGroup> fleets,
                                                  size_t slots);
// [port] #588 the fleet group tabs. Per feed group, its selected members (`units` selected).
std::vector<size_t> fleet_selected_counts(std::span<const HudUnit> units, std::span<const HudFleetGroup> fleets);
// The tab of group `id`: the feed group (null: not in the feed), and its buttons - Merge on the oldest tab when the
// selection spans two or more groups, Split on a tab whose group is only partly selected.
struct HudFleetTabState {
    const HudFleetGroup* group = nullptr;
    bool merge = false, split = false;
};
HudFleetTabState fleet_tab_state(std::span<const HudFleetGroup> fleets, std::span<const size_t> selected, uint16_t id);
// A tab's left click: Select of its members; with Shift added to `selection` (at most 127).
std::vector<uint32_t> fleet_tab_select_ids(std::span<const uint32_t> members, std::span<const uint32_t> selection, bool shift);
// [port: Gabriel] #178 the ground outline of a fleet group: the circle round its live members (`units` ascending id) - their mean position, the farthest member's distance
// plus its select box, plus a 12-unit margin. None without a live member.
struct FleetOutline {
    Vec3 centre{};
    float radius = 0.0f;
};
std::optional<FleetOutline> fleet_outline(const HudFleetGroup& g, std::span<const HudUnit> units, std::span<const HudTypeInfo> types);
// The "+N" fold the selection bar uses (#585): with more entries than `slots`, the entries from the last slot on become
// one overflow entry (every unit not shown, ascending; health -1).
void fold_selection_overflow(std::vector<SelectedGroup>& groups, size_t slots);
// A left click on a selection portrait (#585): the ids of the Select command - the
// group; with Shift the selection without the group; with Ctrl the group's first unit - at most 127.
std::vector<uint32_t> portrait_select_ids(const SelectedGroup& group, std::span<const uint32_t> selection, bool shift, bool ctrl);

// Ability state of a selected group: read-only S9 queries (hud_abilities.hpp group_abilities fills it from
// tactical::abilities::AbilitySystem) or any host callback.
struct HudAbility {
    uint8_t ability_type = 0;   // 1..76 (legacy docs/re/COMMANDS.md §2 TacticalSpecialAbility)
    std::string icon;           // atlas texture (e.g. "i_sa_*.tga")
    float recharge = 1.0f;      // 0..1, 1 = ready (the dial shows recharge x 100 while < 1)
    bool active = false;        // mode on (selected look)
    bool enabled = true;
    bool targeted = false;      // needs a target: a click starts the targeting mode (HudAction)
    uint8_t target_kind = 0;    // targeting.hpp TargetKind (0 = by ability_target_kind); BeginAbilityTargeting `value`
    bool autofire = false;      // autofire on (overlay shown); right click toggles
    std::string tooltip_key;    // MasterTextFile key for the tooltip ("" = the component's)
    std::string name_key;       // the ability's name key (0x43f340: Alternate_Name_Text, else TEXT_TOOLTIP_ABILITY_<n>_NAME)
};
struct HudQueueEntry {
    uint16_t type_index = 0;
    std::string icon{};
    float progress = 0.0f;      // 0..1 (Build_Texture_Name dial)
    uint32_t count = 1;
    uint32_t location = commands::kNoObject;  // Production event location
    uint8_t queue = 0, index = 0;
    int32_t cost = -1;          // the price on the entry's card, < 0 the type's
    bool land = false;          // galactic: ground queue (queue05..09, Build_Queue_Land) instead of space (queue00..04)
};
// #1842 (galactic 0x3e6220, tactical 0x31a940 [H]): a queue's first entry shows its dial and "%d%%". An entry that waits
// gets a full dial, which draws nothing, and no percentage.
void show_queue_progress(ButtonRuntime& button, const HudQueueEntry& entry, bool building);
// One option of the selected builder: a type it can produce now. A build pad's options are the ring Build_00..05 at the
// pad, any other builder's (space station, script marker) take the unit portraits' places s_select_NN (#1841). Host feed
// per frame from the builder's Tactical_Buildable_Objects_* list.
struct HudBuildOption {
    enum class Block : uint8_t {
        None,           // buyable
        QueueFull,      // Tooltip_Text[0] TEXT_PRODUCTION_QUEUE_FULL
        PopCap,         // Tooltip_Text[1] TEXT_PRODUCTION_POP_CAP_REACHED
        Funds,          // Tooltip_Text[2] TEXT_PRODUCTION_INSUFFICIENT_FUNDS
        Prerequisite,   // tech / prerequisite missing [port: disabled, no tooltip]
        Limit,          // build limit reached [port: disabled, no tooltip]
    };
    uint16_t type_index = 0;    // Production event type
    std::string icon;
    int32_t cost = -1;          // credits (text2, gold, under the button); < 0 none
    uint32_t queued = 0;        // entries of this type in the builder's queue (text, > 1 shown)
    Block block = Block::None;  // != None: disabled
};
struct HudReinforcement {
    uint32_t unit = 0;          // reinforcement-pool object (Reinforce event "unit")
    std::string icon;
    uint32_t count = 1;         // #1483: the entry's reserves (one entry per type, 0x316260), drawn "xN" past one
    bool available = true;
};
struct HudProviders {
    std::function<void(const SelectedGroup& group, std::vector<HudAbility>& out)> abilities;
    std::function<void(std::vector<HudQueueEntry>& out)> build_queue;
    std::function<void(std::vector<HudReinforcement>& out)> reinforcements;
};
// [port] One ability button of the selection (#586): the ability and every selected unit of
// the groups having it (sorted).
struct HudAbilityButton {
    HudAbility ability;
    std::vector<uint32_t> users;
};
// The selection's ability buttons: per group (panel order), its abilities (`provider`); distinct ability types take one
// button each, in first-seen order, at most `max` (merged: ready when any group is, active / enabled when any is; the
// seconds left of the readiest group, the shorter on a tie).
std::vector<HudAbilityButton> selection_ability_buttons(std::span<const SelectedGroup> groups, const HudProviders& providers,
                                                        size_t max);

// #2282 The command bar's cards (0x31b590 [H], docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md). One card per selected unit; a squadron or a
// squad is one unit, with its own type's picture, its members' mean health and no shield bar. The cards stand in blocks, one per
// first ability (none first, then by ability number), in columns of two; a block starts a new column.
struct CardBlock {
    size_t first_column = 0, last_column = 0;
    std::vector<uint32_t> ids;  // every unit of the block, ascending
};
struct CardAbilityButton : HudAbilityButton {
    size_t place = 0;     // special_button_NN
    float shift = 0.0f;   // canvas units, to the right
};
struct SelectionCards {
    std::vector<SelectedGroup> slots;        // s_select_NN
    std::vector<CardBlock> blocks;
    std::vector<CardAbilityButton> buttons;  // over the middle of its block: the first ability, and the second of its last card
    std::vector<HudAbilityButton> abilities;  // every ability of the selection, with or without a button (hotkeys)
    std::vector<uint32_t> ids;               // the selection, ascending
};
// While the cards need more than `slots`, the largest group of one type (and ability state) becomes one card, "xN" without bars.
SelectionCards selection_cards(std::span<const HudUnit> units, std::span<const HudTypeInfo> types, const HudProviders& providers,
                               size_t slots);
// [port] With fleet groups on: one entry per type and group (group_selection_fleets), at most `buttons` ability buttons from the left.
SelectionCards fleet_selection_cards(std::span<const HudUnit> units, std::span<const HudFleetGroup> fleets, const HudProviders& providers,
                                     size_t slots, size_t buttons);
// A click on card `slot` (0x30da30 [H]): a single card of one among several blocks selects its whole block, else portrait_select_ids.
std::vector<uint32_t> card_select_ids(const SelectionCards& cards, size_t slot, bool shift, bool ctrl);

// HudAction (hud_action.hpp): a request the HUD cannot turn into a command by itself.

// A 3D model the HUD wants drawn through an ortho camera (radar event models, legacy docs/re/UI.md §1.7: RadarMap.xml
// Event_Model_Name, e.g. I_minimap_*.alo). Model space -> canvas: translate(center) x uniform `scale` (canvas units per
// model unit); drawn by alamo_ui_draw HudModelDrawer at the Models2 step (HUD camera kHudCameraModels2).
struct HudModelDraw {
    std::string model;     // .alo name
    Vec2f center{};        // canvas units
    float scale = 1.0f;    // canvas units per model unit = Event_Model_Scale x canvas width / 2 [M: RadarMap.xml's logical
                           // screen space; the vanilla models are one 20-60 unit quad]
    float age = 0.0f;      // seconds since the event started (animation time)
    uint32_t event = 0;    // RadarEvent id
    bool loop_idle = false;  // plays the model's idle clip, looping; else the bind pose
};

// One objective line (tactical Mission Objectives box, galactic objectives panel).
struct HudObjective {
    enum class State : uint8_t { Active, Complete, Failed };
    std::string text_key;               // MasterTextFile key
    std::u32string text;                // overrides the key when not empty
    State state = State::Active;
    // #691 Lua Add_Objective(text, true): a battle-info line (the panel's TEXT_TEST_BATTLE_INFO_HEADER section, no
    // completed / failed mark), not a numbered objective.
    bool battle_info = false;
};

// An objective's line text: its own `text`, else the key's MasterTextFile entry (GUI escapes resolved), else the key
// itself without a text database.
std::u32string hud_objective_text(const TextDatabase* text, const HudObjective& o);


// Tactical order buttons c_button00..05 (attack, attack-move, move, waypoint, full stop, guard; legacy docs/re/HUD_GAPS.md §5):
// never hidden - visible whenever the tactical command bar is - only enabled / disabled every frame from the local
// player's OWN selected units (enemy / allied units in the selection are ignored):
//   attack      disabled when no own selected unit can attack (attack behaviour)
//   attack-move disabled when none can attack AND none can move
//   move, waypoint, full stop   disabled when none can move (locomotor)
//   guard       disabled when none can attack AND none can move
// controls_locked (story LOCK_CONTROLS / Lua Lock_Controls) disables all six. A Lua GUI_Component_Visibility /
// _Enable call on them (mods only) overrides this (ButtonRuntime::script_visible / script_enabled).
struct HudOrderButtons {
    bool can_attack = false;     // some own selected unit has an attack behaviour
    bool can_move = false;       // some own selected unit has a locomotor
    bool controls_locked = false;
};
inline constexpr uint32_t kOrderButtonCount = 6;  // c_button00..05
bool order_button_enabled(uint32_t button, const HudOrderButtons& s);  // button 0..5 = c_button00..05

// Land b_special_weapon = the bombing-run button (HUD_GAPS §9.1 - §9.3). Never hidden in land, only disabled
// every frame (controls locked, no bombing-run record, run not available); alternate icon 3, tooltip 3
// (TEXT_TOOLTIP_BOMBRUN_BUTTON); the Build_Texture_Name dial is the cooldown. `present` false (no tactical HUD feed): the
// component keeps its data state. In space the same component is the special-weapon button (HUD_GAPS §9.1,
// 0x317d00: icon 0..2 = the weapon's Special_Weapon_Index, a station 2; tooltip 0..2, or 4 TEXT_TOOLTIP_REQUIRES_COMM_ARRAY
// while special weapons are not allowed); `hidden` [port] when the local player has no space special weapon.
struct HudBombingRunButton {
    bool present = false;       // a battle: the HUD drives the button
    bool hidden = false;        // space without a special weapon
    int32_t icon = 3;           // Icon_Alternate_Texture_Name index (land 3)
    int32_t tooltip = 3;        // Tooltip_Text index (land 3)
    bool disabled = true;       // !ready (0x312570)
    float dial = -1.0f;         // 0..1 radial dial (Build_Texture_Name); < 0: none. [port] none when ready (the 0x495250 value
                                // 1.0 draws nothing, as the ability buttons; HUD_GAPS §9.9 item 1 is a probe question)
};

// #717 the land orbital-bombardment switch pb_switch (0x379) and its recharge bar pb_switch_recharge (0x37a), updated every
// frame by 0x314360 [H] (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Orbital bombardment switch"): both hidden unless the
// local player has a bombardment record in land (`shown`); the switch shows Icon_Alternate_Texture_Name entry 0 and is
// enabled when `ready`, else its Icon_Texture_Name, disabled; the bar is filled to `recharge`. `present` false (no battle
// feed): both keep their state (hidden from init). Lua GUI_Component_Visibility / _Enable override as for the other buttons.
struct HudBombardSwitch {
    bool present = false;
    bool shown = false;     // 0x528a10
    bool ready = false;     // 0x528970: available and not in progress
    float recharge = 0.0f;  // 0x5294d0, 0..1
};

// #718 the space Death Star switch deathstar_switch (0x107), updated every frame by 0x31acd0 [H]
// (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Death Star switch"): hidden unless `shown` (space, the local faction is the
// HUD's Empire, the battle has a tactical super weapon); enabled with Icon_Alternate_Texture_Name entry 0 when the TSW is
// ready (state 4) and the switch was not pressed this battle (HUD +0x2040); not pressed and not ready: Icon_Texture_Name,
// disabled; pressed: disabled with the icon it had. `present` false (no battle feed): it keeps its state (hidden from init).
struct HudTswSwitch {
    bool present = false;
    bool shown = false;
    bool ready = false;
    bool pressed = false;
};

// the other command-bar buttons the land / space HUD update enables in the same pass as c_button00..05
// (HUD_GAPS §5.1: "reinforcement availability, retreat allowed") and the reinforcement window's texts. `present` false
// (no battle feed): the components keep their data state. Lua GUI_Component_Visibility / _Enable override (mods).
struct HudCommandButtons {
    bool present = false;
    bool controls_locked = false;    // story LOCK_CONTROLS: all of them disabled
    // b_retreat: enabled when the retreat request would be accepted (BATTLE_TRANSITIONS §3.4 vf9 reason 0). Its
    // Build_Texture_Name dial [port]: the retreat-allowed countdown while it runs (0..1), then the running retreat's
    // countdown; < 0 none.
    bool retreat_enabled = false;
    float retreat_dial = -1.0f;
    // b_reinforcement: enabled when some reinforcement-pad entry can be called (reserve_available); selected look while a
    // drop point is being picked.
    bool reinforce_enabled = false;
    bool reinforce_selected = false;
    // b_special_weapon2 (TEXT_PLACE_BEACON) / b_beacon_t: enabled when no beacon was placed within BeaconPlaceDelay;
    // selected while the beacon point is being picked.
    bool beacon_enabled = false;
    bool beacon_selected = false;
    bool story_enabled = false;      // b_story_arc_t: the battle has story objectives (0x312570 [H]); never hidden
    bool movie_mode = false;         // b_camera_t (TEXT_MOVIE_MODE) selected look
    // reinforcement_counter = number of pad entries (hidden at 0); r_pop_text = "used/cap" population (hidden
    // when there is no cap: land); r_pop_icon shown with it.
    uint32_t reinforce_count = 0;
    int32_t pop_used = -1, pop_cap = -1;
};

// [port: Gabriel, 2026-11-13] Squadron wing buttons: the local player's fighter squadrons (and bomber squadrons) form one
// wing each; a column of buttons at the left edge selects a whole wing with one click (HudAction::WingSelect). Drawn
// only while the wing has a squadron. The original has no such buttons.
struct HudWing {
    std::u32string label;            // "FIGHTERS", "BOMBERS"
    std::u32string hotkey;           // key hint drawn after the label ("F2"); empty = none
    uint32_t squadrons = 0;          // squadrons in the wing (drawn as the count)
    std::vector<uint32_t> ids;       // every member of the wing's squadrons, ascending
    bool selected = false;           // the whole wing is in the selection (the selected look)
};
inline constexpr int32_t kWingHitBase = 0x40000000;  // hit-box ids of the wing buttons (not CommandBarComponents)
inline constexpr size_t kMaxWings = 4;
// A left click on wing button `wing` (#585): HudAction::WingSelect (component kWingHitBase + wing).
HudAction wing_select_action(int32_t wing, std::span<const uint32_t> ids, bool shift, bool ctrl);

// #296 cs_ability_button / cs_ability_text, the tactical special ability palette (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md
// "Ability palette"): the unit the palette is open for (0 = closed) and the pixel of the click that opened it.
struct HudAbilityPalette {
    uint32_t unit = 0;
    Vec2f click_px{};  // pixels, +Y down
};
// [port: Gabriel 2026-12-04] #157: the hit-box id of the fleet cohesion line (a left click: HudAction FleetCohesionToggle)
inline constexpr int32_t kCohesionHitId = 0x45000000;
inline constexpr int32_t kPaletteHitBase = 0x44000000;  // hit ids: + row x 2 (+ 1 for the row's text bar)
inline constexpr float kPaletteReach = 150.0f;           // 0x2ff5a0: closed once the cursor is farther (GUI units)

// #477: see TacticalHudFrame::sell.
struct HudSellButton {
    uint32_t object = 0;
    Vec2f anchor_px{};       // the object's projected point (pixels, +Y down)
    std::u32string name;     // the type's name (Text_ID)
    int32_t refund = 0;      // TacticalBattle::sell_refund
};
// #664 generic_flytext (component 0x37d; 0x2de390 spawns, 0x305890 steps, 0x2ff5a0 places [H]): a short text that
// floats at a world point, e.g. the local player's kill bounty "%+d". Retail steps each record once per HUD update with
// age = game frame - start: past 60 frames it is removed; the alpha is (1 - max(age - 30, 0) / 30) x 255 (solid for 30
// frames, then a 30-frame fade); its 2D offset is (0, -70 x age / 60) added to the projected point in pixels (0x261e40's
// y runs top-down, scaled by +0x100c to pixels, then 0x352650), so the text rises 70 pixels.
inline constexpr int32_t kFlyTextFrames = 60;
struct FlyTextLook {
    bool alive = false;
    uint8_t alpha = 0;
    float rise = 0.0f;  // pixels up
};
FlyTextLook fly_text_look(int32_t age);
struct HudFlyText {
    Vec2f anchor_px{};    // the world point's projected pixel (+Y down)
    float rise = 0.0f;    // fly_text_look
    uint8_t alpha = 255;
    std::u32string text;  // "%+d"
};

// #734 the drag box colours (add_drag_box below).
inline constexpr Rgba8 kDragBoxFill{150, 150, 150, 51};
inline constexpr Rgba8 kDragBoxOutline{150, 150, 150, 255};
inline constexpr float kDragBoxFlickerMax = 0.12f;  // 0x02ee40: the fill alpha's random addition
struct DragBoxColors {
    Rgba8 fill = kDragBoxFill, outline = kDragBoxOutline;
};
// outline = `color`; fill = its rgb at alpha (0.2 + flicker) x 255 (flicker clamped to 0..kDragBoxFlickerMax).
DragBoxColors drag_box_colors(Rgba8 color, float flicker);

struct TacticalHudFrame {
    WorldHudContext world;          // canvas is filled by TacticalHud
    // Radar mapping: world rectangle shown by the radar (the map's playable box).
    float map_min_x = -5000, map_min_y = -5000, map_max_x = 5000, map_max_y = 5000;
    int64_t credits = -1;           // < 0: no credits text [port: retail would show a negative amount]; else "$ 13,000" (hud_credits_text)
    // [port: Gabriel, original screenshot] planet panel above the radar: Text_Planet_tactical (battle planet name),
    // Text_Tactical_Tech ("Tech: 3", TEXT_TECH), Text_Planetary_Pop ("13/20"; Text_Pop_Cap without it); empty / < 0 = blank.
    std::u32string planet_name;
    std::u32string cohesion_text;  // [port: Gabriel 2026-11-13] fleet cohesion line above the planet name ("" = none)
    int32_t tech = -1, pop = -1, pop_cap = -1;
    // FIXPASS_GALACTIC §4.2 bottom-left advisor frame (i_main_skirmish = i_tactical_controls.alo bones: Movie_tactical
    // (50, 288), b_droid_help_tactical (19, 255), Text_tactical_help (65, 309), Text_Planet_tactical (179, 239); the
    // faction frame model b_Help_Droid_{Empire,Rebel,Underworld}_ALT{0,1,2} sits at (45.7, 287.5) behind the movie and is
    // drawn by the shell drawer). Movie_tactical = an Icon, Size 200 x 200 with the bone at its bottom-left corner (capture
    // C2), showing the advisor *_LOOP Bink (a talking head, not a static image). Host feed: the image page holding the loop's current frame, only while an advisor loop
    // plays (-1 = none: the movie component stays hidden [M]), and Movies.xml Alpha (true: straight alpha, PrimAlpha).
    AdvisorMovieFrame advisor;
    uint8_t faction_alt = 1;        // index into per-faction component lists (Blank_Texture_Name: 0 rebel, 1 empire) [port]
    bool shells_loaded = false;     // shell models drawn by alamo_ui_draw: no [port] 2D placeholder frames
    double time = 0.0;              // wall seconds (tooltip delay, blink, flash)
    HudProviders providers;
    // Radar (stage 2): the dynamic pictures (uploaded by the host to their pages; none = backdrop only), pings, camera
    // footprint (ground plane z).
    RadarPictures radar_pictures;
    const RadarEvents* radar_events = nullptr;
    const RadarSettings* radar_settings = nullptr;
    bool radar_footprint = true;
    // [port] Optional camera pivot for the radar fallback heading indicator when looking away from the ground plane.
    bool has_radar_pivot = false;
    Vec3 radar_pivot{};
    // true: the host draws radar_models() (HudModelDrawer) - pings whose event type has an Event_Model_Name then get no
    // [port] dot-ring stand-in; false: every ping draws the ring.
    bool radar_event_models = false;
    float ground_z = 0.0f;
    // #1069 (the blip colour 0x35b4d0 [H]): an icon is tinted with its owner's colour; a neutral owner's is the neutral
    // faction's Color (FoC 100, 100, 100: grey), not the model's team colour. Null: no owner is neutral.
    std::function<bool(int32_t owner)> radar_neutral;
    Rgba8 radar_neutral_color{100, 100, 100, 255};
    // Order feedback.
    std::span<const HudWaypointLine> waypoints;
    // The selected builder (kNoObject = none: no buttons) and its options. A build pad has an anchor, its projected pixel:
    // the ring Build_00..05 (first six) stands around it in the i_build_buttons.alo bone grid (Build_00..02 at y -67,
    // Build_03..05 at y -120; x -54 / -0.5 / 52, canvas units). Without an anchor the options are the command bar row.
    uint32_t builder = commands::kNoObject;
    std::span<const HudBuildOption> build_options;
    bool has_build_anchor = false;
    Vec2f build_anchor_px{};
    // Hard-point reticles (HUD_GAPS §1): the hard points of the hovered ship, or of every capital ship with
    // HudHardPoint::parent set - only the hovered one's are drawn (filter_hardpoints). `images` resolves the stand-alone I_Hard_Point_Reticle_* DDS textures
    // to image pages (the GUI's resolver; null = [port] corner outlines).
    std::span<const HudHardPoint> hardpoints;
    const ReticleTable* reticles = nullptr;
    const GuiImageResolver* images = nullptr;
    const MoveAcks* move_acks = nullptr;
    // Tooltips: cursor pixel for placement.
    Vec2f cursor_px{};
    // #1249 the simple tooltip of the hovered hard point (object_tooltip.hpp; empty: none), drawn at cursor_px.
    std::u32string object_tooltip;
    float object_tooltip_health = 1.0f;
    // [port: Gabriel] sim paused (the pause button's selected look; a click emits pause_event(!paused), orders.hpp) and
    // the queued orders of the units to mark (sim queued_orders(unit), hud_markers.hpp add_queue_markers).
    bool paused = false;
    std::span<const HudOrderQueue> order_queues;
    HudOrderButtons order_buttons;  // c_button00..05 enable state (HUD_GAPS §5)
    HudBombingRunButton bombing_run;  // b_special_weapon in land (HUD_GAPS §9)
    HudBombardSwitch bombard;         // pb_switch / pb_switch_recharge in land (#717)
    HudTswSwitch tsw;                 // deathstar_switch in space (#718)
    // #474 garrison_respawn_counter (0x231): the local player's skirmish start-force re-delivery fill 0..1 (the sim's
    // garrison_respawn), drawn as the component's Build_Texture_Name dial; < 0 hides it.
    float garrison_respawn = -1.0f;
    HudCommandButtons command_buttons;  // b_retreat, b_reinforcement, beacon, movie mode, reinforcement texts
    bool objectives_hidden = false;     // ui3 t01: the Mission Holocron key and b_story_arc_t toggle the objectives box
    // [port: Gabriel, original screenshot] Game Paused banner (pause_shell: yellow TEXT_GAME_PAUSED bar at the top
    // centre, red TEXT_BUTTON_RESUME_GAME button under it - a click emits HudAction::ResumeGame) while `paused`.
    bool pause_banner = true;
    bool dialog_has_focus = false;
    // [port: Gabriel, original screenshot] Mission Objectives box at the bottom right (objective_back / _header_text /
    // _text / _icon components): header (TEXT_TEST_OBJECTIVE_HEADER "Mission Objectives"), a rule, then the numbered
    // objectives word-wrapped to the box. Empty = no box.
    std::span<const HudObjective> objectives;
    std::u32string objectives_header;   // "" = TEXT_TEST_OBJECTIVE_HEADER
    // Drag-select box (legacy docs/re/UI.md §1.1 step 5h "drag rectangle"; Playtest 3): while the world owns a left drag past the drag
    // threshold (InputState ButtonState::dragging), the press -> cursor rectangle in pixels (ButtonState::drag). Drawn
    // by add_drag_box over the same bounds box_select uses on release (drag_select_bounds). The corner marker of the
    // original is the POINTER_DRAG_SELECT_MODE cursor (DragSelectPointer_00), drawn by the cursor pass, not here.
    bool drag_select = false;
    DragRect drag_rect;
    DragBoxColors drag_colors;  // #734 drag_box_colors (Neutral_UI_Color / the local faction's colour)
    std::span<const HudWing> wings;  // [port: Gabriel] squadron wing buttons (HudWing); empty = none
    // [port: Gabriel] fleet groups on in this battle, and the local player's groups (creation order). Off: the bar is the
    // retail one whatever the feed holds.
    bool fleet_groups_on = false;
    std::span<const HudFleetGroup> fleet_groups;
    std::span<const HudFleetGoal> fleet_preview;  // #179: faint circles at these slots (fleet groups on only)
    // #477 tactical_sell (0x217, TACTICAL_COMMANDBAR_COMPONENTS.md "Tactical sell"): the button the host opened over an own
    // object with a sell offer (object 0 = none), at its projected pixel; text sell_button_text(TEXT_BUTTON_SELL, name,
    // refund). A left click sends TacticalSell {object}.
    HudSellButton sell;
    // #296 the ability palette the host opened (unit 0 = none): its rows are the unit's first two abilities
    // (providers.abilities over the unit alone), placed from click_px; closed when the cursor leaves kPaletteReach.
    HudAbilityPalette palette;
    // #296 bribe_display (0x339; TACTICAL_COMMANDBAR_COMPONENTS.md "bribe_display"): while a Tactical_Bribe targeting runs
    // over a target the ability accepts, its cost (AbilitySystem::targeting_bribe_cost, truncated); drawn at the cursor when
    // > 0.
    int32_t bribe_cost = 0;
    std::span<const HudFlyText> fly_texts;  // #664 generic_flytext records in front of the camera
    // #478 skirmish_upgrade (0x232): what the sidebar shows (nullptr: no sidebar), and GameConstants Icons_Per_Column.
    const SidebarInput* sidebar = nullptr;
    int32_t icons_per_column = 13;
};

struct TacticalHudStats {
    WorldHudStats world;
    uint32_t panel_slots = 0, radar_blips = 0, hit_boxes = 0, quads = 0;
    uint32_t ability_buttons = 0, queue_entries = 0, reinforcements = 0, buttons = 0, radar_events = 0;
    uint32_t build_options = 0;                  // options drawn (ring or row)
    uint32_t waypoint_dots = 0, reticles = 0, ack_dots = 0, queue_dots = 0, queue_markers = 0;
    uint32_t radar_ranges = 0;  // #1238: Radar_Range_Icon_Name discs drawn
    uint32_t radar_icons = 0, radar_models = 0;  // blips drawn with Radar_Icon_Name; pings handed out as models
    uint32_t radar_grid_lines = 0;               // #1021 the backdrop grid's line quads
    uint32_t radar_frame_lines = 0;              // #1069 the camera frame's solid lines (inside the radar)
    bool advisor_movie = false;                  // Movie_tactical drew the advisor loop this frame
    bool screen_hidden = false;
    bool tooltip = false;
    bool object_tooltip = false;  // #1249 drawn this build
    bool pause_banner = false;          // Game Paused banner drawn
    bool pause_shell = false;           // #1037 ... on the pause_shell bones (the shell model draws the frame)
    bool sell_button = false;           // #477 tactical_sell button drawn
    uint32_t fly_texts = 0;             // #664 generic_flytext texts drawn
    uint32_t palette_rows = 0;          // #296 ability palette rows drawn
    bool bribe_display = false;         // #296 bribe_display drawn at the cursor
    uint32_t sidebar_slots = 0;         // #478 skirmish_upgrade slots drawn
    bool bombard_bar = false;           // #717 pb_switch_recharge drawn
    uint32_t objectives = 0, objective_lines = 0;
    uint32_t battle_info = 0;           // #691 objectives drawn in the battle-info section
    Vec2f objectives_min{}, objectives_max{};  // the objectives box, canvas units (both 0 = not drawn)
    bool drag_box = false;              // drag-select box drawn
    uint32_t wings = 0;                 // [port: Gabriel] squadron wing buttons drawn
    uint32_t fleet_tabs = 0;            // [port: Gabriel] fleet group header tabs drawn whose centre hits them (#598)
    uint32_t fleet_outlines = 0;        // [port: Gabriel] locked fleet group ground outlines (#178)
    uint32_t fleet_preview = 0;         // [port: Gabriel] move-preview circles (#179)
};

class TacticalHud : private CommandBar {
public:
    TacticalHud() : CommandBar(Mode::Tactical) {}
    // Tables must outlive the HUD. `text` may be null (keys shown as text).
    void init(const ComponentTable& table, const TextureAtlas& atlas, FontCache& fonts, const TextDatabase* text = nullptr);
    using CommandBar::layout;
    using CommandBar::buttons;
    using CommandBar::tooltip;
    using CommandBar::draw_list;
    using CommandBar::resize;
    using CommandBar::hit_boxes;
    using CommandBar::set_constants;
    using CommandBar::set_tooltip_config;
    using CommandBar::canvas;
    // [port: Gabriel] DPI-style UI scale (hud_canvas.hpp; 1 = 100 %, 0 = the original fitted canvas): takes effect on the
    // next resize().
    void set_ui_scale(float s) { canvas_.ui_scale = s > 0.0f ? s : 0.0f; }
    const ComponentTable& components() const { return *table_; }
    // #477: the tactical_sell component (-1 = none in the data): the host's sell cursor over it.
    int32_t sell_component() const { return sell_; }
    // #1037: pause_shell (i_attack_mode.alo: the metal frame, yellow bar and piping of the Game Paused banner; its bones
    // place text_attack and attack_button), -1 = none in the data, and whether the last build wants it shown (paused with
    // the banner on). The host loads it into the tactical ShellSet and sets its visibility (ShellSet::set_visible + apply).
    int32_t pause_shell() const { return pause_banner_.shell; }
    bool pause_shell_shown() const { return pause_banner_.shown; }
    // #1485 (0x2e5580 / 0x316260 [H]): i_main_reinforce shell (frame + r_RRCC / r_pop_* / r_close bones). Its alt selects
    // the row count 0..4 (reinforcement_window_ALT0..4 = min((n - 1) / 4, 4)), not the faction.
    int32_t reinforce_shell() const { return reinforce_shell_; }
    bool reinforce_shell_shown() const { return pad_.open; }
    int32_t reinforce_shell_alt() const { return pad_.alt; }
    // #296: the last build found the palette's unit without an ability, or the cursor out of kPaletteReach (0x2ff5a0
    // closes it then): the host closes it.
    bool palette_closed() const { return palette_closed_; }
    // ui2 t02 (FLASH_SPECIAL_ABILITY, REWARDS 3.6): the special_button_NN component bound to an ability type, -1 when none.
    int32_t ability_component(uint8_t ability_type) const {
        for (const AbilitySlot& s : ability_slots_)
            if (s.component >= 0 && s.ability.ability_type == ability_type) return s.component;
        return -1;
    }
    void set_sfx_hook(HudSfxHook hook) { buttons_.set_sfx_hook(std::move(hook)); }
    // #463 (0x2e5580 [H], docs/re/TACTICAL_HOTKEYS.md "Reinforce"): the reinforcement list (component i_main_reinforce:
    // the r_RRCC pad, r_pop_icon / r_pop_text), closed at init. R and the b_reinforcement click toggle it: an open list
    // closes; a closed one opens only when `allowed` (the host's gates). The next build() draws the new state. An overview
    // level hides it until the camera leaves (0x30efc0 [H]) and refuses the toggle.
    enum class ReinforceListToggle : uint8_t { Closed, Opened, Refused };
    ReinforceListToggle toggle_reinforce_list(bool allowed);
    bool reinforce_list_open() const { return pad_.open && !pad_.hidden; }
    // The world pass runs before update_input clears the released pad.
    uint32_t dragged_reinforcement() const { return pad_.dragged; }
    // The same available pad drives the grab cursor and the press. Valid until the next HUD build.
    const HudReinforcement* draggable_reinforcement(int32_t component) const;
    void close_reinforce_list() { pad_.open = false; }

    void build(const TacticalHudFrame& frame, std::span<const HudUnit> units, std::span<const HudTypeInfo> types,
               const FlyTextList* flytext = nullptr);
    const std::vector<SelectionBlob>& selection_blobs() const { return blobs_; }
    const std::vector<SelectedGroup>& panel_groups() const { return cards_.slots; }
    const TacticalHudStats& stats() const { return stats_; }
    const RadarView& radar_view() const { return radar_view_; }
    // Radar event models of the last build (pings inside the radar whose RadarMap.xml type names a model), in event order.
    const std::vector<HudModelDraw>& radar_models() const { return radar_models_; }
    // The last build left the screen HUD out (the ToggleInterface key or an overview level); its shells go with it.
    bool screen_hidden() const { return stats_.screen_hidden; }

    // The type and price behind a build option or a queue entry, for its encyclopedia pop-up.
    struct BuildSubject {
        uint16_t type_index = 0;
        int32_t cost = -1;
        bool row = false;  // an option in the unit portraits' places
    };
    std::optional<BuildSubject> build_subject(int32_t component) const;
    // Topmost HUD component under a pixel (-1: none) - RouteHooks::hud_hit.
    using CommandBar::hit_test;

    // One frame of HUD input (stage 2): hover / press visuals, SFX hooks, clicks -> commands + host actions. Uses the
    // layout of the previous build() (what the player sees). `routed.world` gives the cursor for radar drags.
    void update_input(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<commands::EventData>& out,
                      std::vector<HudAction>* actions = nullptr);
    // #847 the acknowledgements of this frame's radar moves (cleared by the call); the host shows them as the world
    // moves' (App::move_ack).
    std::vector<MoveAck> take_move_acks() { return std::exchange(move_acks_, {}); }
    // an ability hotkey = a left click on the first ability button (selection panel order) showing
    // `ability_type`: the same command / BeginAbilityTargeting action as the click (`queued` = the queue modifier).
    // False when no button shows it or it is disabled (nothing emitted). Uses the slots of the previous build().
    bool activate_ability(uint8_t ability_type, bool queued, std::vector<commands::EventData>& out,
                          std::vector<HudAction>* actions = nullptr) const;
    // c_button00..05 enabled after the previous build() (HUD_GAPS §5.1 rules, Lua overrides); false when the
    // component is missing or hidden. The order hotkeys (Attack, Move, ...) act only while their button would.
    bool order_button_live(uint32_t button) const;

private:
    struct SlotRect {
        Vec2f center{}, size{};
        uint32_t layer = 0;
    };
    void build_panel(std::span<const HudTypeInfo> types);
    SlotRect slot_rect(int32_t component) const;
    void draw_slot_pad(int32_t component, const SlotRect& at, Rgba8 tint);
    void draw_slot_icon(int32_t component, const SlotRect& at, const std::string& icon, Rgba8 tint);
    void build_abilities(const TacticalHudFrame& f);
    void build_queue(const TacticalHudFrame& f);
    void build_reinforcements(const TacticalHudFrame& f);
    void clear_options();
    void set_option(ButtonRuntime& r, const HudBuildOption& o) const;
    void build_option_row(const TacticalHudFrame& f);
    void build_buy_buttons(const TacticalHudFrame& f);
    void build_radar(const TacticalHudFrame& f, std::span<const HudUnit> units, std::span<const HudTypeInfo> types);
    void build_skeleton(const TacticalHudFrame& f);
    void build_screen(const TacticalHudFrame& frame, std::span<const HudUnit> units, std::span<const HudTypeInfo> types);
    void build_markers(const TacticalHudFrame& f, std::span<const HudUnit> units, HudDrawList& dl);
    void apply_order_buttons(const HudOrderButtons& s);
    void apply_bombing_run_button(const HudBombingRunButton& s);
    void apply_bombard_switch(const HudBombardSwitch& s);
    void apply_tsw_switch(const HudTswSwitch& s);
    void build_bombard_recharge();
    void build_garrison_respawn(const TacticalHudFrame& f);
    void build_sell(const TacticalHudFrame& f);
    void build_palette(const TacticalHudFrame& f);
    void build_bribe(const TacticalHudFrame& f);
    void build_fly_texts(const TacticalHudFrame& f);
    void build_sidebar(const TacticalHudFrame& f);
    void apply_command_buttons(const HudCommandButtons& s);
    void build_objectives(const TacticalHudFrame& f);
    void build_wings(const TacticalHudFrame& f);
    void build_fleet_tabs(const TacticalHudFrame& f);
    void build_fleet_outlines(const TacticalHudFrame& f, std::span<const HudUnit> units, std::span<const HudTypeInfo> types);
    size_t panel_slot_count() const;

    WorldHud world_;
    bool tooltip_modal_ = false;  // #71 t06: the last build had a HUD modal up (no tooltip)
    std::vector<SelectionBlob> blobs_;
    SelectionCards cards_;
    std::vector<int32_t> slot_component_, health_component_, shield_component_;
    std::vector<int32_t> special_button_, special_border_, queue_component_, reinforce_component_;
    struct AbilitySlot : HudAbilityButton {
        int32_t component = -1;
    };
    std::vector<AbilitySlot> ability_slots_;
    struct QueueSlot {
        int32_t component = -1;
        HudQueueEntry entry;
    };
    std::vector<QueueSlot> queue_slots_;
    struct ReinforceSlot {
        int32_t component = -1;
        HudReinforcement entry;
    };
    struct ReinforcementPad {
        std::vector<ReinforceSlot> slots;
        uint32_t dragged = 0;
        int32_t alt = 0;  // #1485 row-count alt 0..4
        bool open = false;
        bool hidden = false;  // by an overview level
    };
    ReinforcementPad pad_;
    const HudReinforcement* reinforcement_at(int32_t component) const;
    void press_reinforcement(int32_t component, std::vector<HudAction>* actions);
    struct BuySlot {
        int32_t component = -1;
        HudBuildOption option;
    };
    std::vector<BuySlot> buy_slots_;
    std::array<int32_t, 6> buy_component_{-1, -1, -1, -1, -1, -1};
    uint32_t builder_ = 0;
    int32_t radar_ = -1, radar_blip_ = -1, credits_ = -1, shell_ = -1, retreat_ = -1;
    int32_t order_button_[6] = {-1, -1, -1, -1, -1, -1};  // c_button00..05
    int32_t garrison_respawn_ = -1;                       // garrison_respawn_counter (#474)
    int32_t flytext_ = -1;                                // generic_flytext (#664)
    int32_t sidebar_ = -1;                                // skirmish_upgrade (#478)
    UpgradeSidebar sidebar_list_;                         // its lists, kept across frames (HUD +0x1130 / +0x1148)
    int32_t sell_ = -1;                                   // tactical_sell (#477)
    uint32_t sell_drawn_ = 0;                             // the object of the sell button drawn this frame (0 = none)
    int32_t palette_button_ = -1, palette_text_ = -1;     // cs_ability_button / cs_ability_text (#296)
    int32_t bribe_ = -1;                                  // bribe_display (#296)
    uint32_t palette_unit_ = 0;                           // the palette's unit of the last build (0 = none drawn)
    std::vector<HudAbility> palette_rows_;                // its rows (at most two)
    bool palette_closed_ = false;
    int32_t palette_hover_ = -1;                          // the palette row under the cursor, -1 none
    int32_t special_weapon_ = -1;                         // b_special_weapon (land: the bombing-run button)
    int32_t pb_switch_ = -1, pb_recharge_ = -1;           // pb_switch / pb_switch_recharge (#717)
    int32_t ds_switch_ = -1;                              // deathstar_switch (#718)
    float bombard_recharge_ = 0.0f;                       // the bar's fill of this frame
    int32_t reinforce_button_ = -1, camera_t_ = -1, story_t_ = -1;  // ui3 t03
    std::array<int32_t, 2> beacon_buttons_{-1, -1};
    int32_t reinforce_counter_ = -1, r_pop_icon_ = -1, r_pop_text_ = -1;                 // ui3 t04
    int32_t reinforce_shell_ = -1, r_close_ = -1;                                        // #1485 i_main_reinforce / r_close
    int32_t planet_text_ = -1, tech_text_ = -1, pop_text_ = -1, movie_ = -1;
    int32_t pause_ = -1, pause_g_ = -1;  // [port: Gabriel] b_play_pause_t / b_play_pause
    bool paused_ = false;
    int32_t obj_back_ = -1, obj_header_ = -1, obj_text_ = -1, obj_icon_ = -1;
    std::vector<std::vector<uint32_t>> wing_ids_;  // [port: Gabriel] members per wing button of the last build
    int32_t wing_hover_ = -1;                      // wing button under the cursor (index), -1 none
    bool cohesion_hover_ = false;                  // [port] #157 the fleet cohesion line is under the cursor
    // [port: Gabriel] fleet groups (#174): every member per header tab of the last build, and each drawn panel slot's
    // rectangle (centre, size, layer; size 0 = not drawn).
    std::vector<std::vector<uint32_t>> fleet_tab_ids_;
    std::vector<std::pair<uint16_t, std::string>> fleet_tab_group_;  // per tab: the group id and name (UTF-8)
    std::vector<size_t> fleet_selected_;  // per feed group: its selected members (this build)
    std::vector<SlotRect> slot_rects_;
    RadarView radar_view_;
    std::vector<HudModelDraw> radar_models_;
    // #1054: a left press on the radar (held), its pixel, and whether it became a drag (past kRadarDragPixels).
    bool radar_press_ = false, radar_drag_ = false;
    int32_t radar_press_x_ = 0, radar_press_y_ = 0;
    float radar_ground_z_ = 0.0f;
    bool space_ = false;
    std::vector<MoveAck> move_acks_;
    uint8_t faction_alt_ = 1;
    TacticalHudStats stats_;
};

// Drag-select box (TacticalHudFrame::drag_select). #734 colours (0x02ee40 [H]): the outline is the box colour (FoC
// Neutral_UI_Color 150,150,150,255), the fill its rgb at alpha 0.2 plus a random 0..0.12 flicker per mouse update; the
// defaults below are the FoC colour without flicker. The 1-pixel outline width is [inferred] (Playtest 3, 41.jpg), both
// inside drag_select_bounds(rect) (the outline covers the press / cursor pixel rows and columns).
inline constexpr uint32_t kDragBoxLayer = 9;                  // [inferred] over the shells / panels, under tooltips (10)
// Appends the fill and the four outline quads (Alpha list, white page) to `dl` on `layer`; returns the quads added
// (0 for an empty canvas). Fill first, then top, bottom, left, right edges; edges collapse into the fill when the box
// is narrower than two pixels.
uint32_t add_drag_box(HudDrawList& dl, const HudCanvas& canvas, const DragRect& rect, uint32_t layer = kDragBoxLayer,
                      const DragBoxColors& colors = {});

// Decimal with thousands separators ("13,000", "-1,250") (original screenshots; the HUD credits text 0x3e6dc0 groups too [H]).
std::u32string hud_thousands(int64_t v);
// #47 t08: the Text_Credits_tactical text. 0x3e6dc0 [H] writes "$ " and the grouped number into Text_Credits (component 6)
// and Text_Credits_tactical (0xf2); every HUD frame (0x2ee40, 0x3c990) passes (int) of the local player's credits, so the text
// jumps to a new amount (no tick: Credits_Scroll_Rate is the end credits roll's). '$' is the fonts' credits sign.
std::u32string hud_credits_text(int64_t credits);
// The Text_Tactical_Tech text: TEXT_TECH, a space and the level ("Tech 3"); "" for tech < 0. `text` null: the key itself.
std::u32string hud_tech_text(const TextDatabase* text, int32_t tech);
// The Text_Planetary_Pop text: "used/cap", or "used" with no cap (cap < 0); "" for used < 0. Shared as hud_tech_text.
std::u32string hud_pop_text(int32_t used, int32_t cap);
// [port: Gabriel] #597 (docs/DECISIONS.md "Fleet cohesion"): the narrowest the Classic fleet cohesion line is squeezed
// into the planet name's Max_Text_Width, as a share of its natural width (a wider line overhangs the width, centred).
inline constexpr float kCohesionMinWidthScale = 0.85f;
// [port: Gabriel] #1094: the gap between the planet name's top and the fleet cohesion line, in name lines. It puts the
// line over the planet panel's top frame (i_main_skirmish: the frame's top edge is about 0.9 name line above the
// name's top) and under Movie_tactical's bone.
inline constexpr float kCohesionLift = 0.78f;
// Reinforce event (legacy docs/re/COMMANDS.md §2 id 12) for a reinforcement unit dropped at a world point.
commands::EventData reinforce_event(uint32_t unit, Vec3 point);
// SetUnitAbilityMode (id 43) toggling `ability` on `units` (max 127).
commands::EventData ability_mode_event(std::span<const uint32_t> units, uint8_t ability, bool on);
// SetAbilityAutofire (id 58).
commands::EventData ability_autofire_event(std::span<const uint32_t> units, uint8_t ability, bool on);
// A click on an ability button (component `component`, named `name`): right -> SetAbilityAutofire toggled; left on a
// targeted ability -> HudAction::BeginAbilityTargeting (`queued` = the queue modifier); left otherwise ->
// SetUnitAbilityMode toggled.
void ability_button_click(const HudAbilityButton& a, int32_t component, const std::string& name, Button button, bool queued,
                          std::vector<commands::EventData>& out, std::vector<HudAction>* actions);
// [port] #587 the production and reinforcement clicks (component `component`, named `name`):
// a queue entry's left click -> TacticalCancel; a buyable option's left click -> TacticalBuy at `builder`; an available
// reinforcement entry's left click -> BeginReinforcement.
HudAction tactical_cancel_action(int32_t component, const std::string& name, const HudQueueEntry& e);
// #588 a fleet tab's right click: HudAction::FleetGroupRename of group `id` (`name` UTF-8); Merge / Split: the fleet
// group command (Merge; Split = Create of the synced selection).
HudAction fleet_rename_action(int32_t component, uint16_t id, const std::string& name);
// [port] #591 the radar rules: whether `u` has a blip (TacticalHud::build_radar's filter 0x35b4d0:
// Is_Visible_On_Radar / _Enemy_Radar, jammed / stealthed hostiles, Lua-hidden, contained and fogged units); a left press or
// drag at world (x, y) -> RadarCameraJump there; a right click with a selection -> the move there and its MoveAck
// (radar_move_click).
bool radar_blip_shown(const HudUnit& u, const HudTypeInfo* t, bool hostile);
// #726 (0x35b4d0 [H]): a Radar_Clip_To_Visible_Region blip's world position, each axis clamped to [min + 400, max - 400]
// of the radar region (a region narrower than 800 clamps to its centre [port]).
Vec2f radar_clip_position(Vec2f p, float min_x, float min_y, float max_x, float max_y);
// #1238 (0x35b4d0 [H]): the world radius of `u`'s radar range disc (Radar_Range_Icon_Name), 0 = none. Only an icon or
// model-box blip gets one (a dot-only blip does not). A BASE_SHIELD whose shield is on: Base_Shield_Radius, and only with a
// range icon (no fallback). Else an active REINFORCEMENT_POINT: Reinforcement_Enabling_Radius. Retail's "active" (0x53d860)
// is a point allied with the local player while the reinforcement list shows, or while a game-mode team record of the
// local player holds [L]; [port] the first part only. |radius| <= 1e-4 draws nothing.
float radar_range_radius(const HudUnit& u, const HudTypeInfo& t, bool allied_local, bool reinforce_list_open);
// #1021 the radar backdrop grid (render 0x26a7d0 [H]): retail tiles i_radar_map_grid.dds (32 x 32 white, alpha 55 on its
// top row and left column only) 25 times across the radar with a wrap sampler, over the terrain, fog and field layers and
// under the blips, in land and space. [port] the HUD sampler clamps, so the grid is drawn as its lines: 25 vertical lines
// from the radar's left edge and 25 horizontal lines from its top edge, one tile (size / 25) apart, each one texel (tile /
// 32) wide, white at alpha 55, on the white page. A texel narrower than a screen pixel (`upp_x` / `upp_y` canvas units per
// pixel) is drawn one pixel wide with its share of the alpha (#2247: 22 at 2560x1440, as measured in retail).
std::vector<HudQuad> radar_grid_quads(Vec2f center, Vec2f size, float upp_x, float upp_y);
// Whether `owner` is hostile to the local player: the host's rule (WorldHudContext::hostile), else any other owner.
inline bool hud_hostile(const WorldHudContext& w, int32_t owner) {
    return w.hostile ? w.hostile(owner) : (owner >= 0 && owner != w.local_player);
}
HudAction radar_jump_action(int32_t component, Vec2f world);
// #847 the radar right-click move: retail's radar order builder 0x3b090 sends the move and calls the move
// acknowledgement 0x418b0, the one the world right click uses (0x3b2d6 land, 0x3b2f2 space), which spawns the ack
// particle and adds the GUI_Movement_Click_Radar_Event_Name radar event (0x41aa2). MoveToPosition at (world, ground_z)
// with the world move's flags from the modifiers (OrderTranslator::move_flags: 0x04, Ctrl+Alt |0x02 guard, else Ctrl
// |0x01 attack) [port: the order toggles and the double click are the world move's only]; the MoveAck at the same point.
// [port] land: retail's per-object "nothing can move" test 0x39ad40 [M] (SFXEvent_GUI_Negative_Feedback, no ack) has
// no sim equivalent the HUD can read; the move is sent and acknowledged.
MoveAck radar_move_click(Vec2f world, float ground_z, bool space, bool ctrl, bool alt, std::vector<commands::EventData>& out);
commands::EventData fleet_button_event(bool merge);
HudAction tactical_buy_action(int32_t component, const std::string& name, uint32_t builder, const HudBuildOption& o, bool shift,
                              bool ctrl);
HudAction begin_reinforcement_action(int32_t component, const std::string& name, const HudReinforcement& r);
// [port] #587 a command-bar button's state under the Lua GUI_Component_Visibility / _Enable overrides (mods; ButtonRuntime
// script_visible / script_enabled, -1 = none): the override when the script set one, else the feed's.
inline bool script_hidden(int8_t script_visible, bool feed_hidden) { return script_visible >= 0 ? script_visible == 0 : feed_hidden; }
inline bool script_disabled(int8_t script_enabled, bool feed_disabled) {
    return script_enabled >= 0 ? script_enabled == 0 : feed_disabled;
}
// The tactical production / reinforcement slots of the command bar (TacticalHud::init).
inline constexpr int kTacticalBuyButtons = 6, kTacticalQueuePlaces = 5, kTacticalQueueSlots = 2 * kTacticalQueuePlaces, kReinforceRows = 5, kReinforceColumns = 4;

}  // namespace alamo::ui
