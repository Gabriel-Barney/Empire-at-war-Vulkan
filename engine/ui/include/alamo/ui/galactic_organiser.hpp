#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/ui/tactical_hud.hpp"

namespace alamo::ui {

struct GalacticHudFrame;
struct GalacticProviders;
struct GalacticMapPad;
struct GalacticPlanetInfo;
struct GalacticPlanetStack;

// GalacticFleetSlot::type of a unit the host did not classify: it is never merged into a stack.
inline constexpr uint32_t kNoSlotType = 0xFFFFFFFFu;
struct GalacticFleetSlot {
    uint32_t object = 0;
    std::string icon;
    uint32_t count = 1;
    bool selected = false;
    // legacy docs/re/UI.md §7.2: units of one fleet with the same type share one organiser pad (a stack with a count). Host: the unit's
    // object type index; kNoSlotType = its own stack. Land-force slots ignore it.
    uint32_t type = kNoSlotType;
    // [port: Gabriel, 2026-11-13] the unit's player-given name (galactic GalacticSim::object_name; "" = none): shown as the
    // pad's tooltip; a named unit gets a pad of its own (never merged into a type stack).
    std::u32string name{};
    // #515 (legacy docs/re/UI.md §7.4): the unit is its fleet's lead (galactic GalacticSim::pathfinder): the pane's first lead
    // shows on the header pad q{n}_0000, not in a stack. no_lead: its type may not lead (table-2 property 0x2c, the
    // TACTICAL_SUPER_WEAPON flag [M]): a drop on the header pad is refused.
    bool lead = false;
    bool no_lead = false;
    // #1083 garrison board only: the unit is not the local player's (0x3e3a20 disables its Pad_NN); own units drag.
    bool foreign = false;
};
// One fleet in orbit at the selected planet, as the organiser sees it (legacy docs/re/UI.md §7.2). The HUD, not the host, decides which
// of the three panes q1 / q2 / q3 it fills, from `slot`, `enemy` and the planet's GalacticPlanetInfo::orbit_local; the
// provider order only breaks ties. Several fleets can share a pane (own slot-0 fleets, every foreign fleet): their stacks
// follow each other from the pane's first pad.
struct GalacticFleet {
    uint32_t fleet = 0;                 // fleet object id
    std::vector<GalacticFleetSlot> units;
    int32_t slot = -1;                  // the fleet's own orbit slot 0..2 (galactic FleetState::slot); -1 = unknown, first free pane [port]
    bool enemy = false;                 // not the local player's (foreign or allied): drawn in pane 0, not draggable, clicks do nothing [port]
    std::u32string name{};              // [port: Gabriel] player-given fleet name ("" = none): the q{n}_fleet header's tooltip
    int32_t emblem = -1;                // index into the map fleet's alternate icon list
    // The map stack's badges (GalacticPlanetStack::stealth / raid): the pane's icon_fleet0{n} marker shows the first fleet's.
    bool stealth = false, raid = false;
};
struct GalacticBuildOption {
    uint16_t type_index = 0;
    std::string icon;
    int32_t cost = -1;
    bool enabled = true;
    bool structure = false;             // placed before the units in the b_Create_NN grid
    std::string tooltip_key;
    // The player's production-disabled list (story ENABLE / DISABLE_BUILDABLE, REMAINING_GAPS §1.5: read by the GUI build
    // bar 0x3145c0, not by buildability). Host: GalacticSim::production_disabled(player, type). Listed greyed, clicks
    // ignored, no tooltip line (GALACTIC_DIALOGS §5.1.1).
    bool production_disabled = false;
    // GALACTIC_DIALOGS §5.1.1: the build tab the option is listed on - land when Build_Cost_Credits > 0 and it
    // needs a ground base level or is a DUMMY_GROUND_STRUCTURE, space otherwise (host rule). Only the current tab's
    // options take pads; every pad is drawn on the tab's Blank_Texture_Name (land amber, space blue).
    bool space = false;
    // §5.1.1: GUI_Row 0 -> row 0 = the odd pads b_Create_01, 03 .. (lower row); any other GUI_Row -> row 1 = the even pads
    // b_Create_00, 02 .. (upper row). Each row fills from the left in list order; options past its 13 pads are dropped.
    uint8_t row = 1;
    // why the pad is greyed (GalacticSim::can_enqueue at the planet). != None -> disabled; the b_Create_NN
    // Tooltip_Text entry follows the reason (0 TEXT_PRODUCTION_QUEUE_FULL, 1 _POP_CAP_REACHED, 2 _INSUFFICIENT_FUNDS; other
    // reasons: no tooltip) and a left click plays the GUI negative feedback (HudAction::BuildRefused) instead of sending
    // a Production command the sim would refuse. Host: also set enabled = (block == None).
    HudBuildOption::Block block = HudBuildOption::Block::None;
    uint32_t queued = 0;  // the local player's entries of this type in the planet's queues (Text_Offset2 line, > 0 shown)
    // #1124: the type's Build_Cost_Credits (0x3711c0 with no planet: type +0x86c); the price colour compares `cost` with
    // it (galactic_price_color). < 0: unknown, the base colour.
    int32_t base_cost = -1;
};

struct GalacticOrganiserDrag {
    bool from_fleet = false;  // a fleet header or a fleet's unit; false: a land unit
    uint32_t fleet = 0;       // the source fleet (0: a land unit)
    uint32_t unit = 0;        // the dragged unit (0: the whole fleet or garrison)
    uint32_t planet = 0;      // a map fleet's or garrison's planet; 0: an organiser pad (at the selected planet)
    // #763 (0x3d0790 [H]): a Ctrl drop of a Stackable pad moves every unit of its stack. The merge, launch and land rows
    // and the fleet-slot rows onto an own fleet then send their command once per unit here, in stack order; empty =
    // `unit` alone. [port] The detach, move and new-fleet slot rows keep the one unit (retail's per-unit detach, op 4's
    // server side, is not traced).
    std::vector<uint32_t> stack;
    bool shared_slot = false;  // whole fleet on the combined slot-zero button
};

// Fleet drag and drop (P4 completion; CommandBarComponents Drag_And_Drop on q{n}_fleet, q{n}_RRCC, land_fleet_NN).
// FleetManagement ops per legacy docs/re/AI_GALACTIC.md / legacy docs/re/AI_GALACTIC_2.md §5.4 (op names [M]): 0 form fleet, 2 detach, 3 merge,
// 4 launch, 5 land. [port] payload use: target = destination fleet / planet, fleet = source fleet (kNoObject = none /
// new), unit = the dragged unit (kNoObject = the whole fleet).
// The op codes and the event come from engine/commands (commands::FleetOp, commands::fleet_management_event), shared
// with the galactic sim.

// Drop rules [port]: a press on a draggable pad that moves more than 4 pixels starts a drag (the pad's icon follows the
// cursor on layer 12); the release decides:
//   fleet header / unit -> another fleet's pad      FleetManagement merge {target = that fleet, fleet = source, unit}
//   land unit -> a fleet pad                        FleetManagement launch {target = fleet, unit}
//   fleet header / unit -> a land_fleet pad         FleetManagement land {target = selected planet, fleet, unit}
//   fleet header -> a planet in the world           MoveObjectToObject {fleet, planet} (not its own planet)
//   fleet unit -> a planet                          MoveObjectToObject {unit, planet} (the sim splits it off)
//   fleet unit -> empty space                       FleetManagement detach {target = selected planet, unit} (new fleet)
//   map fleet -> its planet or the land-forces      FleetManagement land {target = that planet, fleet} (#1821: the sim turns
//     button on it                                  a landing on a defended foreign surface into the invasion)
//   map garrison -> another planet                  FleetManagement op 6 {target = its planet, a = that planet, b = 2} (#1822)
// Same-fleet drops and land units dropped in the world do nothing. A drop swallows the click of that release.
// Fleet-slot drops (playtest 3, base 40.jpg; the slot ovals shown during a drag, one g_planet_fleet instance per slot; [inferred] drop semantics - the specs give the slots, not the drop rules):
//   same planet, slot holds another own fleet   fleet / unit: FleetManagement merge {target = that fleet, fleet, unit};
//                                                land unit: launch {target = that fleet, unit}
//   same planet, empty slot                     whole fleet: FleetManagement slot (op 8) {target = planet, fleet,
//                                                slot}; fleet unit: detach {target = planet, fleet, unit, b = slot}
//                                                (the new fleet takes that slot); land unit: op 6 {target = planet,
//                                                unit, a = planet, b = slot} (launched as a new fleet in that slot)
//   another planet's slot (empty or own fleet)  whole fleet: op 8 {planet, fleet, slot, a = destination} then
//                                                MoveObjectToObject {fleet, planet} (it takes the slot on arrival, or
//                                                merges into the fleet in it); unit (fleet or land): op 6 {target =
//                                                its planet, unit, a = destination, b = slot}
//   another planet's enemy slot                 as above without the slot choice
//   a map garrison (#1822, 0x3d5530)            as a land unit, with unit = kNoObject: every unit of the planet's garrison
//   own slot, enemy slot at the same planet     nothing
// The slots live in the sim (playtest 3 t07, galactic FleetState::slot): a drop only issues the commands below and the
// host feeds the resulting slot back through GalacticPlanetStack::slot. Slot choices ride in the payload: op 8 {slot}
// re-slots / merges in place; op 8 {slot, a = planet} is the slot to take on arrival there (ahead of the move order);
// `b` = the slot a new fleet takes (detach, launch, op 6 with its destination).
inline constexpr int32_t kMapFleetIndex = 3;  // GalacticDrag::fleet_index of a fleet dragged from its map button
// ui4 t04 / t13 planet map drags (GALACTIC_PLANET_MAP §6), GalacticDrag::fleet_index: an orbit stack land_fleet_NN, a landed
// unit on unit_padNN, a structure on build_pad00..32. Drops (SetMarkerID = commands::ev::set_marker_id, kind 53):
//   orbit stack -> map_window       FleetManagement detach + land = kFleetLand {target = planet, fleet, unit} (one unit;
//                                    not while the surface is full)
//   orbit stack -> unit_padNN       SetMarkerID {unit, pad's marker}, the same landing; an occupant of that pad is launched
//                                    into a new fleet (kFleetMoveNew {target = planet, unit, a = planet}) [port: op 4 + op 0
//                                    in one command] and sent SetMarkerID -1
//   unit pad -> unit pad            SetMarkerID for each unit with its new pad's marker (swap; an empty pad just takes it)
//   unit pad -> land_fleet_NN       launch into a new fleet (as above) + SetMarkerID -1
//   build pad -> build pad          00..32, both tag 1 (or both 2): SetMarkerID for each moved structure (swap or move)
inline constexpr int32_t kMapOrbitIndex = 4, kMapUnitPadIndex = 5, kMapBuildPadIndex = 6;
struct GalacticDrag {
    bool active = false;
    int32_t component = -1;      // dragged pad
    int32_t fleet_index = -1;    // 0..2 organiser fleet, -1 land forces (unit 0: a map garrison), kMapFleetIndex = a g_planet_fleet map button
    uint32_t fleet = 0;          // source fleet object (0: land unit)
    uint32_t planet = 0;         // map button: the fleet's or garrison's planet (drops on it do nothing); 0 = organiser / land pads
    uint32_t unit = 0;           // dragged unit (0: the whole fleet)
    bool no_lead = false;        // #515: the dragged unit may not be a fleet lead (GalacticFleetSlot::no_lead)
    std::string icon;
    Vec2f cursor_px{};
    int32_t over_component = -1; // HUD pad under the cursor
    int32_t over_planet = -1;    // index into the frame's planets (GalacticHudFrame::planets) under the cursor, -1 none
    bool over_fleet = false;     // over another fleet's pad
    bool valid = false;          // a drop here does something
    bool landing = false;        // map fleet: it may land on `planet` (GalacticProviders::land_destination)
    int32_t over_slot = -1;      // fleet slot 0..2 under the cursor (g_planet_fleet instance), -1 none
    uint32_t over_slot_planet = 0, over_slot_fleet = 0;  // that slot's planet / fleet (0 = empty slot)
    int32_t layers = 0;          // map fleet: pancake layers drawn under the dragged icon (Drag_Back)
    Rgba8 tint{};                // map fleet: its pancake's owner tint (GalacticPlanetStack::owner_color)
    std::vector<uint32_t> merged_fleets;  // map fleet: GalacticPlanetStack::merged_fleets, merged into `fleet` ahead of a drop's order
    // #763 (docs/re/COMMAND_BAR_DRAG.md "Ctrl-drag of a stack"): the dragged pad's units (an organiser stack's members,
    // else the one unit), its text (the count), its Stackable and Can_Drag_Stack flags; and +0x7dd, Ctrl held && the
    // pad's Can_Drag_Stack, set each frame of the drag. The drop reads Ctrl as it is then (HUD +0x21a9).
    std::vector<uint32_t> stack;
    std::u32string text;
    bool stackable = false;
    bool can_drag_stack = false;
    bool whole_stack = false;
    uint32_t origin = 0;  // planet of the pressed pad, retained across a redraw
    int32_t map_marker = -1;
    uint8_t map_tag = 0;
};

// [port: Gabriel] #613 the organiser rules GalacticHud's organiser calls.
//
// The "Drop rules" rows above: onto a fleet pad (merge / launch), onto the land forces (land), onto a planet in the world
// (move), onto empty space (detach), and onto a fleet slot ("Fleet-slot drops": an empty pane, a slot oval). An ability
// row stays Classic's (GalacticFleetOrganiser::drop).
struct GalacticDropTarget {
    enum class Kind : uint8_t {
        Other,       // another HUD component: nothing
        Fleet,       // a fleet's pad (its header or a unit stack)
        LandForces,  // the land forces
        World,       // no HUD component: the planet under the cursor, or empty space
        Slot,        // a fleet slot (an empty organiser pane = its slot, a map slot oval): galactic_slot_drop
    };
    Kind kind = Kind::Other;
    uint32_t fleet = 0;      // Fleet: that fleet; Slot: the fleet in it (0: an empty slot)
    bool foreign = false;    // Fleet / Slot: not the local player's, never a target (legacy docs/re/UI.md §7.2)
    bool on_planet = false;  // World: over a planet, `planet`
    uint32_t planet = 0;     // World: that planet; Slot: the slot's planet
    int32_t slot = -1;       // Slot: 0..2
};
// Appends the drop's commands to `out` (nullptr: a dry run, the drop highlight) and returns whether there are any.
bool galactic_organiser_drop(const GalacticOrganiserDrag& drag, const GalacticDropTarget& target, uint32_t selected_planet,
                             std::vector<commands::EventData>* out);
// The "Fleet-slot drops" rows above for a Slot target: an own fleet's slot at the drag's planet merges / launches; an
// empty one there re-slots the whole fleet (op 8) or makes the unit a new fleet in it (detach / op 6, `b` = the slot);
// another planet's slot moves there (op 8 with the destination, then MoveObjectToObject; a unit: op 6).
bool galactic_slot_drop(const GalacticOrganiserDrag& drag, const GalacticDropTarget& slot, uint32_t selected_planet,
                        std::vector<commands::EventData>* out);
// legacy docs/re/UI.md §7.2: the organiser pane q1 / q2 / q3 each fleet in orbit fills (GalacticHud::build_fleets). Orbit owner = the
// local player: slot k -> pane k, every slot-0 fleet in pane 0, non-local fleets (allied ones too) in none. Otherwise every
// non-local fleet -> pane 0, slot 1 -> pane 1, slots 0 and 2 -> pane 2 [M]. A fleet without a slot or whose pane is taken
// takes the first empty pane in feed order [port, as the map]; with none left it is in no pane. A drop on an empty pane k
// makes a new fleet in slot k.
inline constexpr size_t kOrganiserPanes = 3;
std::array<const GalacticPlanetStack*, kOrganiserPanes> galactic_map_slots(const GalacticPlanetInfo& planet);
using GalacticOrganiserPanes = std::array<std::vector<const GalacticFleet*>, kOrganiserPanes>;
void galactic_organiser_panes(std::span<const GalacticFleet> fleets, bool orbit_local, GalacticOrganiserPanes& panes);
// #1151 (layout dispatch 0x3e85e5..0x3e86e8 [H], docs/re/PLAYTEST3_UI_ANSWERS.md §2.2): the planet's orbit is the local
// player's (own-orbit builder 0x3e2cf0) only when no visible non-empty fleet in orbit belongs to another player (allies
// included) and the orbit controller (0x3f9270: the starbase owner, else the first unhidden orbiting fleet's owner, else
// the first hidden one's, else none) is the local player; otherwise the foreign-orbit builder 0x3e1b70 runs.
// `foreign_fleet_visible`: some fleet in orbit with live units, not every one of them hidden, has an owner other than `me`.
bool galactic_orbit_local(int32_t me, int32_t orbit_controller, bool foreign_fleet_visible);
// legacy docs/re/UI.md §7.2: one fleet's units as organiser stacks in feed order. Units of one type (GalacticFleetSlot::type)
// share a stack; a kNoSlotType unit and a named unit take one of their own.
struct GalacticUnitStack {
    GalacticFleetSlot slot;         // its first unit, the counts summed, selected when any member is
    std::vector<uint32_t> members;  // every unit in it: a click selects them, a drag takes the first (slot.object)
};
void galactic_unit_stacks(std::span<const GalacticFleetSlot> units, std::vector<GalacticUnitStack>& out);
// #515 / #669 (legacy docs/re/UI.md §7.4, stack builder 0x3cac60): a fleet's lead, its first unit with `lead` and an object;
// nullptr when it has none. Both organisers show the lead apart: the overload below leaves `lead` (nullptr: none) out of
// the stacks.
const GalacticFleetSlot* galactic_fleet_lead(std::span<const GalacticFleetSlot> units);
void galactic_unit_stacks(std::span<const GalacticFleetSlot> units, const GalacticFleetSlot* lead, std::vector<GalacticUnitStack>& out);
// #515 / #669: the commands of a drop that makes `unit` (of fleet `from`, a unit that may lead) the lead of fleet `to`:
// with `merge` the unit first joins `to` (FleetManagement merge), then every other unit of `leads` loses its lead and
// `unit` takes it (SetGUIIndex kNoGuiIndex / kPathfinderGuiIndex).
void galactic_lead_events(uint32_t from, uint32_t unit, uint32_t to, bool merge, std::span<const uint32_t> leads,
                          std::vector<commands::EventData>& out);
// The planets on screen for drop picking: each visible planet that projects, its centre and radius in pixels.
struct GalacticPlanetScreen {
    uint32_t planet = 0;
    size_t index = 0;           // into the frame's planets
    float x = 0, y = 0, r = 0;  // pixels
};
void galactic_planet_screens(const GalacticHudFrame& f, std::vector<GalacticPlanetScreen>& out);
// The nearest planet within max(1.2 r, 24 px) of pixel (px, py): its index in `planets`, -1 none.
int32_t galactic_planet_at(std::span<const GalacticPlanetScreen> planets, float px, float py);

// A draw registers the identities of its visible targets. Only picking uses coordinates.
// A press copies the source so a redrawn pane cannot silently substitute a different unit.
class GalacticFleetOrganiser {
public:
    struct PadSlot {
        int32_t component = -1;
        GalacticBuildOption option;
        HudQueueEntry queue;
        bool is_queue = false;
        std::vector<uint32_t> select;  // fleet / land pads
        // drag and drop
        bool draggable = false;
        int32_t fleet_index = -1;      // 0..2 organiser pane, -1 land forces
        bool foreign = false;          // organiser pad of a non-local fleet: no drag, no click, no drop target (legacy docs/re/UI.md §7.2)
        uint32_t fleet = 0, unit = 0;  // unit 0 = fleet header; a stack: its first unit (a drag takes that one unit)
        bool empty = false;            // an empty organiser pad shown while dragging (legacy docs/re/UI.md §7.3): fleet 0 = a pane without a fleet
        bool lead_pad = false;         // #515: the pane's header pad q{n}_0000 (its fleet lead, or empty)
        bool no_lead = false;          // #515: the unit may not lead (GalacticFleetSlot::no_lead)
        std::string icon;
        std::u32string name;           // [port] the fleet's (header) or the unit's (stack of one) name, "" = none
        uint8_t map_tag = 0;           // a planet-map build pad's tag (GalacticMapPad::tag)
        int32_t map_marker = -1;       // a planet-map pad's marker id (GalacticMapPad::marker)
        uint32_t planet = 0;
        bool map_window = false;
        bool build_target = false;
    };
    // g_planet_fleet / g_planet_land_forces buttons of the last build (one component, many instances).
    struct StackHit {
        Vec2f min{}, max{};  // canvas
        int32_t component = -1, slot = -1;
        uint32_t fleet = 0, planet = 0;  // fleet 0: an empty slot oval
        std::vector<uint32_t> merged_fleets;  // GalacticPlanetStack::merged_fleets
        bool draggable = false;
        bool enemy = false;
        bool destination = false;
        int32_t layers = 0;
        Rgba8 tint{};  // GalacticPlanetStack::owner_color
        std::string icon;
        bool land = false;
        bool selected = false;
        uint8_t alpha = 255;
        GalacticDropTarget target() const { return {GalacticDropTarget::Kind::Slot, fleet, enemy, false, planet, slot}; }
    };
    struct AbilityRow {
        Vec2f min{}, max{};
        uint32_t planet = 0;
        int32_t component = -1;
        std::string name;
        Rgba8 tint;
    };
    struct Hit {
        const PadSlot* pad = nullptr;
        const StackHit* stack = nullptr;
        const AbilityRow* ability = nullptr;
        bool world = false;  // includes empty space
        const GalacticPlanetScreen* planet = nullptr;
    };
    struct FleetStack {
        const GalacticFleet* fleet = nullptr;
        GalacticFleetSlot slot;
        std::vector<uint32_t> members;
    };
    struct Pane {
        const GalacticFleet* lead_fleet = nullptr;
        const GalacticFleetSlot* lead = nullptr;
        std::vector<FleetStack> stacks;
        bool empty_targets = false;
    };
    void clear_panes() { for (auto& pane : panes_) pane.clear(); }
    void add_slot(size_t pane, int32_t component) { panes_[pane].push_back(component); }
    const auto& panes() const { return panes_; }
    Pane arrange(size_t pane, std::span<const GalacticFleet* const> fleets, bool orbit_local);
    void clear_fleet_order() { order_.clear(); }
    void write_fleet_order(ByteWriter& w) const;
    bool read_fleet_order(ByteReader& r);

    void begin_frame(const GalacticHudFrame& frame, uint32_t selected);
    void add_pad(PadSlot pad) { pads_.push_back(std::move(pad)); }
    void add_stack(StackHit stack) { stack_hits_.push_back(std::move(stack)); }
    void add_ability(AbilityRow row) { ability_rows_.push_back(std::move(row)); }
    std::span<const PadSlot> pads() const { return pads_; }
    const PadSlot* pad_of(int32_t component) const;
    const StackHit* stack_at(const HudCanvas& canvas, int32_t component, float x, float y) const;
    bool take_pop(uint32_t fleet, std::span<const uint32_t> units);
    struct Destinations { bool fleet, land; };
    Destinations destinations(const GalacticProviders& providers, uint32_t planet);
    bool highlight(const StackHit& target);
    Hit highlighted(const HudCanvas& canvas, int32_t component, Vec2f px);
    static void stack_ids(std::vector<uint32_t>& ids, uint32_t first, std::span<const uint32_t> merged);
    struct MapPadState { bool disabled, pulse; double pulse_start; };
    MapPadState add_map_pad(const GalacticMapPad& pad, int32_t component, uint32_t planet, bool foreign, bool draggable);
    bool orders_slot(Button b) const { return b == slot_order_button_ && !slot_sources_.empty(); }
    bool order_stack(const StackHit& target, Button b, std::vector<commands::EventData>& out);
    const GalacticDrag& drag() const { return drag_; }
    void cancel_drag() {
        press_ = {};
        drag_ = {};
        map_pulse_start_ = -1.0;
    }
    // A draggable pad of the last build (cursor CAN_GRAB).
    bool draggable(int32_t component) const;
    static constexpr int32_t kDragThresholdPx = 4;
    bool update(const RoutedInput& routed, bool ctrl, double now, const HudCanvas& canvas, const ComponentTable& table,
                const HudButtons& buttons, std::vector<commands::EventData>& out, std::vector<HudAction>* actions);
    // No output means preview. The same decision drives the cursor, highlights and release.
    bool drop(const GalacticDrag& drag, const Hit& hit, bool ctrl, std::vector<commands::EventData>* out = nullptr,
              std::vector<HudAction>* actions = nullptr);

private:
    Hit pick(const HudCanvas& canvas, int32_t component, Vec2f px) const;
    GalacticDrag source(const Hit& hit, const ComponentTable& table, const HudButtons& buttons) const;
    bool resolve(const GalacticDrag& drag, const Hit& hit, bool ctrl, std::vector<commands::EventData>* out,
                 std::vector<HudAction>* actions);
    bool selected_order(const StackHit& target, std::vector<commands::EventData>* out) const;
    bool map_drop(const GalacticDrag& drag, const PadSlot* over, std::vector<commands::EventData>* out) const;
    bool lead_drop(const GalacticDrag& drag, const PadSlot& over, std::vector<commands::EventData>* out) const;
    bool reorder_stack(const GalacticDrag& drag, const PadSlot& target, bool commit);
    void remember_transfer(const PadSlot& target, const GalacticOrganiserDrag& source);
    // A transfer can be pending or rejected. Reserve a destination without losing the source position.
    using FleetOrder = std::map<std::pair<uint32_t, uint32_t>, uint32_t>;  // (fleet, unit) -> pad
    FleetOrder order_;
    std::array<std::vector<int32_t>, kOrganiserPanes> panes_;
    std::array<std::vector<uint32_t>, kOrganiserPanes> pane_leads_;
    uint32_t selected_id_ = 0, map_planet_ = 0;
    std::vector<uint32_t> dragged_;
    bool map_surface_full_ = false;
    double map_pulse_start_ = -1.0;  // §4.6: when the valid drop pads started pulsing (the drag's first build), -1 none
    bool ctrl_ = false;  // #763 Ctrl held (update_input; HUD +0x21a9)
    // #767 (0x3095c0 / 0x350df0 [H]): units an organiser drop moved (their GUI record +0x30). The first pad that shows one
    // away from its source fleet scales up (Scale_Duration) and drops it. [port] (tier 1) An entry unseen for 5 s goes;
    // any organiser or land-force drop that sends a command records its units (retail's writers per row are [M]).
    struct PadPop {
        uint32_t unit = 0, from_fleet = 0;
        double since = 0.0;
    };
    std::vector<PadPop> pops_;
    std::vector<PadSlot> pads_;
    std::vector<StackHit> stack_hits_;
    std::vector<AbilityRow> ability_rows_;
    GalacticDrag drag_;
    struct Press {
        Vec2f px{};
        GalacticDrag source;
    };
    Press press_;
    std::vector<GalacticPlanetScreen> planet_px_;
    std::vector<GalacticOrganiserDrag> slot_sources_;
    Button slot_order_button_ = Button::Right;
};

}  // namespace alamo::ui
