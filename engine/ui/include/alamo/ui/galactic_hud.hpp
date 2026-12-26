// P4 galactic HUD (legacy docs/re/UI.md §1.6, §2.2-2.3): the galactic command bar shell (i_main_commandbar =
// i_galactic_controls.alo), the fleet organiser (i_main_organize = i_galactic_organize.alo), per-planet labels, the
// selected planet's info, build buttons and queue, fleet / land-force pads and the story objectives panel.
//
// Data (CommandBarComponents.xml):
//   planet labels   g_planet_name (EmpireAtWar-Bold 7, Offset 30 0), g_planet_value (credits, Offset 30 -11),
//                   g_political_control (6-level bar), g_ground_level / g_space_level (5-level bars, Default_Offset
//                   72 -26 / 72 -13), g_conflict / g_hero / g_smuggler / g_bounty_hunter icons (Offset 30 -16, row),
//                   g_planet_ring (every planet); alpha by galactic zoom (§1.6): state 1 -> 255 max(0, 1 - 10 z),
//                   state 2 -> 255 max(0, 10 (z - 0.9)), state 3 -> 0, [port] state 0 -> 255
//   top bar text    Text_Credits, Text_Pop_Cap, Text_Day_Counter, Text_Planet, Text_Planetary_Income, Text_Tech_Level
//   build           b_Create_NN (one grid: structures, then units) with Build_Texture_Name dials; queueNN
//                   (Build_Queue) -> commands::ev::production (cancel on click)
//   fleets          q1/q2/q3_RRCC (rows 00..04 x columns 00..06; RRCC 0000 = the fleet's first unit), q1..q4_fleet,
//                   land_fleet_00..19 -> HudAction::GalacticSelect
//   objectives      objective_back (i_tooltip_back + faction frame, Size 266 x 14, Default_Offset 383 -180 /
//                   _Widescreen 530 -350), objective_header_text (Text_Color2 = failed), objective_text (Size x = line
//                   length, y = line spacing; Text_Color2 = completed), objective_icon (checked_box / failed_box)
//   abilities       g_special_ability (#455, docs/re/GALACTIC_ABILITY_ROWS.md "The row"): while an own map fleet
//                   (g_planet_fleet) is dragged, at most one row per visible planet, the one
//                   GalacticProviders::drag_special_ability gives for that fleet there. A drop on a row at the fleet's
//                   own planet -> HudAction::Button "g_special_ability" (unit = fleet, ids = {planet}); at another planet
//                   -> MoveObjectToObject {fleet, planet}, the planet drop's move (0x3d2900 [M]). [port] (docs/DECISIONS.md
//                   "Galactic ability rows") the row centre = planet centre + Offset (Offset -48 -20: left of and below
//                   the planet, +Y up like the labels);
//                   Blank_Texture_Name frame, icon = the row's icon or Icon_Alternate_Texture_Name[faction],
//                   Mouse_Over_Texture_Name[faction] on the row under the cursor, text at Text_Offset (+Y down,
//                   Right_Justified); label alpha.
// [port] choices: label Offset / Default_Offset read with +Y UP (the data comment on g_conflict: "y = distance to shift the
// status icons down" with -16); planet name coloured by the owner; status icons in a row 2 units apart; political
// control level = round(control x (levels - 1)); fleet pad order row-major; objectives panel anchored at
// Default_Offset (canvas centre + offset, +Y down) - widescreen variant above 4:3; objective lines wrapped at
// objective_back Size.x - 24 units; without shell bones components sit at apply_galactic_fallback_layout positions.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/ui/command_bar.hpp"
#include "alamo/ui/hud_canvas.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/ui/hud_panels.hpp"
#include "alamo/ui/picking.hpp"
#include "alamo/ui/tactical_hud.hpp"

namespace alamo::ui {

class FontCache;

float planet_label_alpha(int32_t zoom_state, float zoom_fraction);

// GALAXY_MAP_PRESENTATION §1.4: five ships per layer, at most five layers.
constexpr uint32_t fleet_stack_layers(uint32_t units) {
    return units >= 25 ? 5u : (units + 4) / 5;
}

// GALAXY_MAP_PRESENTATION §1 (supersedes the row layout): one entry per orbiting fleet (up to three buttons around the
// planet: slot 0 upper-left, 1 above, 2 upper-right) plus one land-forces entry (button just above the planet centre).
// Host feed per fleet: owner (enemy), unit count, representative icon (§1.4: hero with the lowest Ranking_In_Category,
// else the unit with the highest max tactical health; Icon_Name), its slot, stealth / raid flags.
struct GalacticPlanetStack {
    int32_t faction = 0;        // owner's Icon_Alternate_Texture_Name index: fleet tooltip only (never drawn on the map)
    std::string icon{};         // representative unit's Icon_Name ("" = stack only)
    uint32_t count = 1;         // pancake layers 0..5 when `units` is 0 (older feeds)
    uint32_t units = 0;         // unit count: layers = min(ceil(units / Ships_Per_Stack 5), 5)
    int32_t slot = -1;          // the fleet's own orbit slot 0..2 (fleet +0xc0 -> +0x48); -1 = first free
    bool enemy = false;         // not the local player's: takes slot 0 when the orbit is not the local player's
    bool stealth = false;       // every unit stealthed -> i_icon_stealth.tga badge
    bool raid = false;          // raid fleet -> i_icon_raid.tga badge (stealth wins)
    bool land = false;          // g_planet_land_forces instead of g_planet_fleet (first land entry only)
    bool selected = false;
    // The fleet object this button stands for (host feed; 0 / kNoObject = not clickable). Left click on the button ->
    // HudAction GalacticSelect {ids = {fleet}, unit = planet, value = slot 0..2 (-1 land)}; right click: nothing [port].
    // A press on an own fleet's button (enemy = false, g_planet_fleet Drag_And_Drop) that moves > 4 px drags the fleet
    // (GalacticDrag fleet_index = kMapFleetIndex, planet = its planet): drop on another planet -> MoveObjectToObject
    // {fleet, planet}; on an organiser fleet pad -> FleetManagement merge; on the land pad -> land (only at the selected
    // planet); on its own planet or the land-forces button there -> land or invade (#1821). The own land-forces entry drags the whole
    // garrison (#1822; `fleet` is then the planet's id).
    uint32_t fleet = 0;
    // #1477 / #1478 (0x2efb40 counts every fleet in a slot, 0x3f9370): the local player's other slot-0 fleets at this
    // planet, drawn in this one button with `fleet`. A click selects them all; a drag first merges them into `fleet`
    // (FleetManagement op 3), as retail's drag handlers 0x3d02e0 / 0x3d1490 consolidate slot 0 through 0x3d5050.
    std::vector<uint32_t> merged_fleets{};
    // GALAXY_MAP_PRESENTATION §1.4 (0x3df060): the button's colour is white and its secondary colour the owner faction's.
    // [M] drawn as a tint of the pancake stack texture (the rim is grey / white art; the unit icon and the badges stay
    // white). Host: the owner's Factions.xml <Color> (which faction field the original reads is not traced).
    Rgba8 owner_color{255, 255, 255, 255};
    // [port: Gabriel 2026-12-04] #157 (docs/DECISIONS.md "Fleet and ship names"): the local player's own name for this
    // fleet ("" = none, the default). Drawn under the button in the planet name's font and the owner's colour.
    std::u32string name{};
};
// Credit amounts can be negative: this one means "no value, blank text".
inline constexpr int64_t kNoGalacticAmount = INT64_MIN;
struct GalacticPlanetInfo {
    uint32_t planet = 0;     // planet object id
    Vec3 position{};
    float radius = 50.0f;    // world radius (ring size)
    std::u32string name;
    // g_planet_value (GALAXY_MAP_PRESENTATION §1.7): "+N" while the b_filters0 toggle is on; host: the planet income when the
    // local player may see it, else the planet base value; < 0: no value text.
    int32_t credits = -1;
    int64_t income = kNoGalacticAmount;  // Text_Planetary_Income of the selected planet, may be negative
    // #1025 (0x3ea1b0 / 0x3e8a80 [H]): the map colour of the planet name, value text, ring, level pips and radar blip, and
    // of the selected planet's Text_Planet / Text_Planetary_Income readout. Host: the faction colour lookup (0x33e340:
    // <Color>, or the #468 simplified colours) of galactic GalacticSim::map_owner - the owner when the local player sees
    // the ownership and the planet is revealed, else the Neutral faction.
    Rgba8 owner_color{255, 255, 255, 255};
    float political_control = -1.0f;  // 0..1, < 0 none (g_political_control is never drawn on the map, §1.7)
    // §1.7 level pip rows (b_filters1): g_ground_level_pips i < ground_max, full owner colour for i < ground_level, half
    // intensity above; the same for space (g_space_level_pips, max 5). Levels count as 0 when the local player may not
    // see them (starbase_info / groundbase_info, REMAINING_GAPS §6.3). max < 0: no row.
    int32_t ground_level = -1, space_level = -1;
    int32_t ground_max = -1, space_max = -1;
    bool starbase_info = true, groundbase_info = true;
    // §1.7 status row: g_smuggler = the local player siphons income here, g_smuggled = another player does (both shown to
    // every viewer); g_bounty_hunter [M].
    bool conflict = false, smuggler = false, bounty_hunter = false;
    // GALAXY_MAP_PRESENTATION §1.5: one g_hero medal per faction with a hero on the surface (orbiting heroes show only in
    // their fleet slot, Gabriel 2026-10-29) [inferred: surface only]. With GalacticHudFrame::simplified_colors (#468,
    // 0x3ec380 [H]) g_hero's "you" alternate (hero_you: a hero allied to the local player) and g_enemy_hero (enemy_hero)
    // replace the three faction medals.
    bool hero_rebel = false, hero_empire = false, hero_underworld = false, hero_you = false;
    bool selected = false, visible = true;
    // GALACTIC_DIALOGS §5.3: Text_Allegiance_A emblem of the owner (Icon_Alternate_Texture_Name index: 0 rebel, 1 empire,
    // 2 underworld, 3 pirate, 4 jabba / hutt), < 0 = no emblem (neutral). Host: the owner faction's index.
    int32_t allegiance = -1;
    // GALAXY_MAP_PRESENTATION §1.3: the orbit owner is the local player (fleets keep their slots); false = enemy fleets
    // go to slot 0, an own slot-0 fleet to slot 2.
    bool orbit_local = true;
    // OI 2026-10-28 [port: Gabriel, original screenshot]: fogged (render kGalFogged): the name stays, the garrison /
    // stack icons are hidden. garrison_icon: the strongest garrison unit's Icon_Name, drawn inside the planet;
    // stacks: fleet / land-force stacks under the name (orbiting heroes show only in their fleet slot, Gabriel 2026-10-29). Planet name drawn upper-case in owner_color (host: the owner faction's colour,
    // neutral grey).
    bool fogged = false;
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q2, labels 0x3ea1b0 / TextButton 0x350ed0): the name label's size class 0 / 1 / 2
    // (planet_label_class; 0 when the local player cannot see the ground base info), the g_planet_name
    // Alternate_Font_Name entry the name is drawn in.
    int32_t label_class = 0;
    std::string garrison_icon;
    std::vector<GalacticPlanetStack> stacks;
    // ui4 t03 / t10 (GALAXY_MAP_PRESENTATION §1.7). b_filters2: the planet type's Encyclopedia_Weather_Icon on g_weather and
    // Planet_Ability_Icon on g_planet_ability ("" = none), fogged planets too. Status row: g_build (the local player owns
    // the planet and a production queue there has an entry), g_corruption_icon = corruption_icon ("" none; on a corrupted
    // planet it needs b_filters2, the uncorrupted-planet info icon of a Benefits_From_Corruption faction does not).
    // g_enemy_hero (Icon_Alternate index, < 0 none) shows only with simplified colours (#468). credit_level is no
    // longer drawn (g_credit_bar does not exist in retail). g_corruption_text: the transition line, "" none.
    std::string weather_icon, ability_icon;
    int32_t credit_level = -1;
    bool building = false, smuggled = false, corrupted = false;
    std::string corruption_icon;
    int32_t enemy_hero = -1;
    std::u32string corruption_text;
};
// the galactic map filters (GALAXY_MAP_PRESENTATION §1.1, HUD +0x21c4 bits 0x3cd120): b_filters0 credit value,
// b_filters1 base level (ground / space level pips), b_filters2 ability / weather, b_filters3 hero (the fleet button's
// representative icon prefers the hero). Toggles, all off at start.
inline constexpr uint32_t kFilterCredit = 1, kFilterBaseLevel = 2, kFilterAbilityWeather = 4, kFilterHero = 8;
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
// HudObjective: tactical_hud.hpp.
// One g_special_ability row (CommandBarComponents: TextButton beside the planet): the dragged fleet's ability kind at
// that planet (#455, retail 0x3eb200 [H]). Retail never disables a row; its frame and icon are tinted orange (f7,aa,46)
// (#318).
// mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q2): a planet's label class from its ground structure count: below
// Num_Structures_For_Medium_Planet_Name 0, below Num_Structures_For_Large_Planet_Name 1, else 2.
constexpr int32_t planet_label_class(size_t structures, int32_t medium, int32_t large) {
    const auto n = static_cast<int64_t>(structures);
    return n < medium ? 0 : n < large ? 1 : 2;
}
// Entry `index` of a component's Alternate_Font_Name list (split on spaces / commas, 0x51a280); "" when out of range.
std::string alternate_font_entry(std::string_view list, int32_t index);

struct GalacticSpecialAbility {
    std::u32string text;        // row text; "" = text_key
    std::string text_key;       // MasterTextFile key (the kind's TEXT_ABILITY_SLOT_*)
    std::string icon;           // icon over the frame ("" = Icon_Alternate_Texture_Name[faction]: the faction symbol)
};
// #1840: the sell button of an own unit or structure (docs/re/GALACTIC_SELL.md).
struct GalacticSellOffer {
    std::u32string name;         // the type's name
    int32_t refund = 0;
    bool in_production = false;  // disabled, with TEXT_PRODUCTION_IN_PROGRESS01: a queued item needs the structure
};
struct GalacticProviders {
    std::function<std::optional<GalacticSellOffer>(uint32_t object)> sell_offer;  // nullopt: it cannot be sold
    // An empty drag uses the current selection. A map button can drag several fleets as one.
    std::function<bool(std::span<const uint32_t> drag, uint32_t planet)> fleet_destination;
    // #1821: whether the dragged map fleet may land on (or invade) the planet it orbits; unset = never. While it may, the
    // planet's g_planet_land_forces button takes the drop, also when no garrison shows (0x3ec380).
    std::function<bool(std::span<const uint32_t> drag, uint32_t planet)> land_destination;
    std::function<void(uint32_t planet, std::vector<GalacticBuildOption>& out)> build_options;
    std::function<void(std::vector<HudQueueEntry>& out)> build_queue;
    // Organiser (legacy docs/re/UI.md §7): every fleet in orbit at the planet that the local player may see (own, allied, or visible and
    // not stealthed), each with its slot and enemy flag; any number, the HUD places them in the three panes.
    std::function<void(uint32_t planet, std::vector<GalacticFleet>& out)> fleets;
    std::function<void(uint32_t planet, std::vector<GalacticFleetSlot>& out)> land_forces;  // max 20
    std::function<void(std::vector<HudObjective>& out)> objectives;                        // StorySession objectives
    // #455: the g_special_ability row of the dragged map fleet (its object id) at `planet`; false = none there.
    std::function<bool(uint32_t fleet, uint32_t planet, GalacticSpecialAbility& out)> drag_special_ability;
};

// GALACTIC_DIALOGS §1: the battle-pending prompt. Shells pending_battle_shell (i_attack_mode_choice.alo: Begin +
// Auto-Resolve) and story_pending_battle_shell (i_attack_mode_single.alo: Begin only), top-centre; host loads both into
// the galactic ShellSet and applies GalacticHud::shell_visibility(). Title = planet + TEXT_TACTICAL_{SPACE,LAND}_BATTLE_
// IS_PENDING in Battle_Pending_Message_Color. graph_left / graph_right: the side's icon on a fleet_empty /
// fleet_stacks_01..05 pancake stack (offset 3 per layer, icon scale 0.75). No Retreat. Clicks: HudAction BattleBegin /
// BattleAutoResolve. The galaxy stays paused while it is up (host).
struct GalacticBattleSide {
    std::string icon;        // representative icon (hero / commander portrait, else the lead unit's Icon_Name)
    uint32_t units = 0;      // force size
    int32_t stack = -1;      // pancake layers 0..5 (0 = fleet_empty); < 0 = min(5, ceil(units / 5)) [port divisor]
};
struct GalacticBattlePrompt {
    bool active = false;
    bool single = false;     // story_pending_battle_shell (auto-resolve forbidden: tutorial / story / player flag, §1.4)
    bool space = true;       // TEXT_TACTICAL_SPACE_ vs _LAND_BATTLE_IS_PENDING
    std::u32string planet;   // planet display name
    std::u32string title;    // overrides planet + key when not empty (MP countdown text)
    GalacticBattleSide left, right;  // left = the local player's force, right = the enemy
};
// A screen-text line (GALACTIC_DIALOGS §2.1 / §3.1): "The mission holocron has been updated." (white), the auto-resolve
// result line TEXT_AR_* (red 255, 24, 39). The host owns the timing (alpha = fade). The notices continue the
// left-aligned transmission column, below its wrapped lines and under any open dialog.
inline constexpr uint32_t kScreenTextLayer = kHudLayers - 3;
struct GalacticScreenText {
    std::u32string text;
    Rgba8 color{255, 255, 255, 255};
    uint8_t alpha = 255;
};
inline constexpr Rgba8 kAutoResolveTextColor{255, 24, 39, 255};
// The story presenter and the standalone galactic HUD share the tutorial_text column.
struct StoryTextLook {
    float back_width = 512.0f, line_step = 11.0f;
    std::string back_texture = "i_tooltip_back.tga";
    Rgba8 back_color{255, 255, 255, 220};
    Vec2f text_offset{};
    HudTextStyle style;
};
StoryTextLook story_text_look(const ComponentTable& table, FontCache& fonts, const HudCanvas& canvas);
uint32_t add_galactic_screen_text(HudDrawList& dl, FontCache& fonts, const HudCanvas& canvas, std::span<const GalacticScreenText> lines,
                                  Vec2f first, const StoryTextLook& look, float width);
// Auto-resolve loss notice (0 major, 1 regular, 2 minor). Wins leave the news to ownership-change stories.
std::u32string auto_resolve_text(const TextDatabase* text, bool space, bool win, int32_t magnitude,
                                 std::u32string_view faction, std::u32string_view planet, int64_t losses);
// TEXT_AR_HERO_LOSS "##0 defeated at ##1" per dead named hero.
std::u32string auto_resolve_hero_loss_text(const TextDatabase* text, std::u32string_view hero, std::u32string_view planet);
// One host shell visibility wish of the last build (GalacticHud::shell_visibility): ShellSet::set_visible(component,
// visible), then ShellSet::apply(layout) when anything changed.
using GalacticShellVisibility = ShellVisibility;

// the FoC planet map ("Base Layout", legacy docs/re/GALACTIC_PLANET_MAP.md), drawn while GalacticHudFrame::
// advanced_map_open. The host feeds the pads (placed by the planet's land-map UI markers, game::planet_map_pads), the
// ground forces in orbit and the caps; the HUD draws map_shell's components and turns drags into commands.
struct GalacticMapPad {
    bool unit_pad = false;      // unit_padNN, else build_padNN
    int32_t index = 0;          // NN
    Vec2f uv{};                 // marker position 0..1 across the map (§4.3; [port] y up)
    std::string icon;           // occupant's Icon_Name ("" = the pad's own art: blank, or the reinforce / bunker icon)
    int32_t alt = -1;           // Icon_Alternate_Texture_Name index (§4.2 build_pad40..79: 0 bunker, 1 build pad); -1 = faction
    uint32_t object = 0;        // the structure or landed unit on it (0: empty or a structure type): drag source
    uint8_t tag = 0;            // §4.2 pad data slot 3: 1 In / Out, 3 Specific
    // §4.6: the pad draws its Blank_Texture_Name (game::map_pad_draws_blank; false: a Specific build pad shows its held
    // type's icon or nothing, #1024).
    bool blank = true;
    int32_t marker = -1;        // the pad's UI marker id (SetMarkerID target of the drops)
    bool dimmed = false;        // §4.4 step 2: tint (255, 255, 255, 192)
    float shield = 0.0f;        // §4.4: shield_range.tga diameter as a fraction of the map width (0 = none)
};
struct GalacticMapStack {       // §5: one land_fleet_NN stack
    uint32_t unit = 0, fleet = 0;  // representative unit and its fleet
    uint32_t count = 1;
    std::string icon;
};
struct GalacticPlanetMap {
    uint32_t planet = 0;        // the planet object (land target)
    bool foreign = false;       // §1.1 foreign view (HUD +0x2ae4): every pad and stack disabled, no drag
    // §3.1 the land-map picture: "<Land_Tactical_Map>.dds" through `images`; "" or unresolved -> maptemp.dds.
    std::string picture;
    const GuiImageResolver* images = nullptr;
    std::vector<GalacticMapPad> pads;
    std::vector<GalacticMapStack> orbit;  // land_fleet_00..19
    bool surface_full = false;  // §5: landed units >= Max_Ground_Forces_On_Planet: the stacks are disabled
    // §7: unit_cap_number "%d/%d" (landed units, any owner / the garrison pad count), building_cap_number (ground special
    // structures / Special_Structures_Land); a cap < 0 hides the number.
    int32_t units = 0, unit_cap = 10, structures = 0, structure_cap = -1;
    std::string weather_icon, ability_icon;  // §1.2 step 6: weather / planet_bonus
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

struct GalacticHudFrame {
    std::vector<GalacticOrganiserDrag> slot_sources;  // selected fleets and individual units
    bool alternate_mouse = false;
    View view;                   // galactic camera (make_view of the GalacticCameraController's params)
    int32_t zoom_state = 0;       // galactic camera zoom state (§1.6)
    float zoom = 0.0f;            // zoom fraction z
    std::span<const GalacticPlanetInfo> planets;
    int64_t credits = kNoGalacticAmount;
    int32_t pop = -1, pop_cap = -1, day = -1, tech = -1;
    int64_t income = kNoGalacticAmount;  // total income per day (Text_Day_Credits), may be negative
    uint8_t faction_alt = 1;      // per-faction component lists [port] (Blank_Texture_Name 0 rebel, 1 empire)
    bool shells_loaded = false;   // shells drawn by alamo_ui_draw ShellDrawer
    bool organize_open = true;    // fleet organiser shown for the selected planet
    // Show free fleet slots on reachable planets during selection or drag.
    bool show_fleet_slots = false;
    // Tint of the empty ovals (R5, base 40.jpg: Empire blue on every planet, unowned Felucia too). [inferred] the local
    // player's Factions.xml <Color> (host); no base shot of another faction's ovals.
    Rgba8 empty_slot_color{255, 255, 255, 255};
    bool objectives_open = true;
    std::u32string objectives_header;  // "" = TEXT_TEST_OBJECTIVE_HEADER (#45 t08)
    double time = 0.0;
    Vec2f cursor_px{};
    bool dialog_has_focus = false;
    GalacticProviders providers;
    // §5.1.1 (0x3e8a80): the selected planet's surface is accessible. False forces the space tab and disables
    // b_planet_tab (the dial cannot reach the land tab either).
    bool land_tab_allowed = true;
    // ui4 t10 (GALAXY_MAP_PRESENTATION §1.7, 0x3e83a0): the organiser's Text_Land_Fleet = TEXT_BASE_LAYOUT, second line
    // (Text_Offset2) TEXT_UNKNOWN while the local player may not see the selected planet's ground forces; hidden on a
    // destroyed planet.
    bool planet_destroyed = false, ground_forces_unknown = false;
    // #1068 (0x3e8a80 -> 0x3e1280 [H]): the organiser's structure row Planet_structure_00..08 under the board. Host: the
    // selected planet's Special_Structures_Land (0x372740; -1 = absent), the icons of its special structures in list order
    // (empty unless the local player sees them, PlanetInfo::SpecialStructures 0x50c300) and that visibility.
    int32_t structure_slots = -1;
    std::span<const std::string> structure_icons;
    std::span<const uint32_t> structure_objects;  // their object ids, as structure_icons
    bool structures_seen = true;
    // #1083 (0x3e3a20 -> 0x3095c0 [H]): the land garrison standing on the close-up board, Pad_00..09. Shown while the
    // organiser is, only when `garrison_shown` (host: the surface is accessible, 0x375220, and the local player sees the
    // ground company contents or count, 0x50b970 / 0x50ba40). One unit per pad (`garrison[k]` -> Pad_k, no stacking): its
    // "big_" + Icon_Name art when the atlas has it, else the icon; "i_button_unknown.tga" unless `garrison_known`
    // (GroundCompanyContents). Host: the planet's surface units allied with its owner, [port] in surface order (retail
    // keeps a per-unit pad index). A known pad of a local player's unit (GalacticFleetSlot::foreign false) is a land drag
    // source, as a land_fleet_NN pad; the others are not (0x347b20 disables them).
    std::span<const GalacticFleetSlot> garrison;
    bool garrison_shown = false, garrison_known = false;
    bool paused = false;        // [port: Gabriel] b_play_pause look; a click emits pause_event(!paused) (orders.hpp)
    // IDC_SIMPLIFIED_FACTION_COLORS or a tutorial player (#468, 0x3ec380 [H]): the you / enemy hero medals instead of the
    // faction medals.
    bool simplified_colors = false;
    // Day pips (legacy docs/re/HUD_GAPS.md §4): the fiscal-cycle (income) timer as 10 balance_pip clones from the bone fight_bar_g
    // of i_main_commandbar, left to right, pip width apart (Pixel_Align: snapped to the pixel centre). k = floor(10 x
    // cycle_fraction) clamped 0..9: pips 0..k alternate texture 1 (i_bar_fight_blue), k+1..9 texture 0 (i_bar_fight_red);
    // pip k shows the Selected (i_bar_fight_flash) art while day_pip_flash. Host: cycle_fraction = (galactic mode frame -
    // cycle start frame) / cycle length (round(30 x Fiscal_Cycle_Time_In_Secs) = 1350 frames); < 0 hides the pips.
    float cycle_fraction = -1.0f;
    bool day_pip_flash = true;
    // The advanced (full-screen) planet map is open (HUD +0x2a34): the first day pip sits on the bone day_clock of map_shell
    // (planetary_mode.alo) instead of fight_bar_g (HUD_GAPS §4.2). Host: map_shell's bones must be in layout() (ShellSet
    // load of "map_shell" + apply); [port] without that bone the pips stay on fight_bar_g.
    bool advanced_map_open = false;
    // what the open planet map shows (GALACTIC_PLANET_MAP §1.2-§7). While advanced_map_open the command bar and
    // organiser shells are hidden (shell_visibility), the planet labels, ability rows, build pads and queue are not
    // drawn, the radar moves to radar_galactic_adv_map, and only components on a shell bone are drawn.
    GalacticPlanetMap planet_map;
    // GALACTIC_DIALOGS §4: the organiser (i_main_organize) and planet_info show only while organize_open (host: selected
    // planet && planet close-up) and the advanced planet map is closed. NOTE host: advanced_map_open must mean the FoC
    // planet map (advanced_planetary / map_shell), not the zoomed planet view, or the organiser never shows.
    // §1 battle prompt, §2.1 holocron flash (b_story_arc_g Flash_Texture_Name while a chapter is unread), screen text.
    GalacticBattlePrompt battle;
    bool holocron_flash = false;
    std::span<const GalacticScreenText> screen_text;
    // FIXPASS_GALACTIC §4.2: the advisor *_LOOP Bink in Movie_galactic, placed as Movie_tactical (TacticalHudFrame). Host feed:
    // the image page holding the loop's current frame, only while a loop plays; -1 = nothing drawn.
    AdvisorMovieFrame advisor;
    // §5.1 build tab shown (the pads' colour follows each option's `space`); informational.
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
// Fleet-slot drops (playtest 3, base 40.jpg; the slot ovals of GalacticHudFrame::show_fleet_slots, one g_planet_fleet
// instance per slot; [inferred] drop semantics - the specs give the slots, not the drop rules):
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
};

// [port: Gabriel] #613 the organiser rules GalacticHud's organiser calls.
//
// The "Drop rules" rows above: onto a fleet pad (merge / launch), onto the land forces (land), onto a planet in the world
// (move), onto empty space (detach), and onto a fleet slot ("Fleet-slot drops": an empty pane, a slot oval). An ability
// row stays Classic's (GalacticHud::drop).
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
// The galactic radar's mapping (GalacticHud::build_radar): centre `at`, `size`; +X right, +Y up.
// #575 (legacy HUD_GAPS §10.1, the radar click 0x3d1260 [H]): retail maps the galactic radar to a fixed galaxy extent,
// x in +-380 and y in +-460 about the origin (cursor offset from the radar's centre / its half size x 380 / x 460). The
// port draws and clicks on that one mapping (maintainer decision 2026-11-25), whatever the planets' spread.
inline constexpr float kGalacticRadarHalfX = 380.0f;
inline constexpr float kGalacticRadarHalfY = 460.0f;
// Every FoC galaxy fits the fixed extent (#575). TR KnownLarge spans x -746..1497,
// y -1393..1071. Its retail blips match the 43 x 55 component Size about the
// shell bone. [port] If the galaxy still exceeds 95% of the round radar,
// centre its bounds and widen the extent to keep all blips on the dial.
// This fallback remains a tier 1 gap for unverified oversized layouts.
struct GalacticRadarFit {
    float half_x = 0.0f, half_y = 0.0f;  // half extents; 0: no planets, no mapping
    float z = 0.0f;                      // the planets' mean height (the camera footprint's plane)
    Vec2f center{};                      // galaxy point at the centre of the clickable rectangle
    Vec2f to_canvas(Vec2f at, Vec2f size, float wx, float wy) const {
        return {at.x + (wx - center.x) / half_x * 0.5f * size.x, at.y + (wy - center.y) / half_y * 0.5f * size.y};
    }
    Vec2f to_world(Vec2f at, Vec2f size, Vec2f c) const {
        return {center.x + (c.x - at.x) / (0.5f * size.x) * half_x, center.y + (c.y - at.y) / (0.5f * size.y) * half_y};
    }
    bool mapped() const { return half_x > 0.0f && half_y > 0.0f; }
    bool shows(float wx, float wy) const { return std::fabs(wx - center.x) <= half_x && std::fabs(wy - center.y) <= half_y; }
};
// Fixed extent first, then the shell inset if it fits, then the wider fallback.
GalacticRadarFit galactic_radar_fit(std::span<const GalacticPlanetInfo> planets, GalacticRadarFit inset = {});

// #75 t04 [port] (a test-build defect; retail's 1024 x 768 layout never meets it): the resource row's Text_Tech_Level
// (left-justified from `tech_left`, `tech_w` wide), Text_Pop_Cap (right-justified to `pop_right`, `pop_w` wide, its
// i_icon_planet_pop icon ending at `icon_right`) and Text_Credits (right-justified to `credits_right`, `credits_w` wide)
// share one line of the resource panel (legacy docs/re/GALACTIC_DIALOGS.md §5.3: bones x 66 / 184 / 289). The port's
// fonts and UI-scale text growth can make them run together; each factor narrows its line (HudTextStyle::width_scale,
// at most to half, fit_width_scale) to keep `gap` canvas units before the next item. 1 = unchanged.
struct GalacticResourceRowFit {
    float tech = 1.0f, credits = 1.0f;
};
GalacticResourceRowFit galactic_resource_row_fit(float tech_left, float tech_w, float pop_right, float pop_w, float icon_right,
                                                 float credits_right, float credits_w, float gap);
// #1068 (0x3e1280 [H]): how many of the `pads` structure pads (Planet_structure_00..) the organiser shows: one per
// visible structure, then the empty pads with an index under `slots` (Special_Structures_Land; < 0 counts as none).
int32_t galactic_structure_pads_shown(int32_t structures, int32_t slots, int32_t pads);
// The camera's footprint on that radar: the bounding box (a = min, b = max corner, canvas) of `view`'s four ground corners
// at the fit's height, clipped to the rectangle; false when less than a unit wide or high (not drawn).
bool galactic_radar_view(const GalacticRadarFit& fit, const View& view, Vec2f at, Vec2f size, Vec2f& a, Vec2f& b);
// ui4 t07 (HUD_GAPS §10.1): a left click at canvas point `c` of that radar -> HudAction::RadarCameraJump {component, name,
// x, y = the galaxy point}; false (nothing) for another button, without a mapping or for an empty rectangle.
bool galactic_radar_click(const GalacticRadarFit& fit, Vec2f at, Vec2f size, Vec2f c, int32_t component, const std::string& name,
                          Button button, HudAction& out);

struct GalacticHudStats {
    uint32_t labels = 0, label_icons = 0, buttons = 0, build_buttons = 0, queue_entries = 0, fleet_slots = 0,
             land_slots = 0, garrison_pads = 0, objectives = 0, hit_boxes = 0, ability_rows = 0, radar_blips = 0;
    Vec2f objectives_min{}, objectives_max{};  // the objectives panel, canvas units (both 0 = not drawn)
    uint32_t battle_info = 0;  // #691 objectives drawn in the battle-info section
    uint32_t garrison_icons = 0, stack_icons = 0;  // planet icons (OI 2026-10-28)
    uint32_t fleet_names = 0;                      // [port] #157 named fleets' labels under their map buttons
    uint32_t planet_rings = 0, planet_values = 0;  // g_planet_ring, g_planet_value
    uint32_t level_pips = 0, weather_icons = 0, ability_icons = 0, credit_bars = 0, corruption_texts = 0;  // ui4 t03
    bool tooltip = false;
    bool radar_view = false;  // camera footprint drawn on the minimap
    bool radar_backdrop = false;  // opaque radar rectangle drawn under the shells (build_radar)
    uint32_t day_pips = 0, day_pips_lit = 0;  // balance_pip clones drawn / of them blue
    enum class DayPipAnchor : uint8_t { None, FightBar, DayClock, Fallback };
    DayPipAnchor day_pip_anchor = DayPipAnchor::None;  // where the first pip was placed
    Vec2f day_pip_origin{};                            // first pip centre (canvas, pixel-snapped)
    bool battle_prompt = false, battle_prompt_shell = false;  // §1 banner drawn / on its shell bones
    uint32_t battle_graphs = 0, screen_text_lines = 0;
    bool advisor_movie = false;  // Movie_galactic drew the advisor loop this frame
    bool sell_button = false;                          // #1840 g_ground_sell drawn
    bool pause_banner = false;                         // Game Paused banner drawn
    bool organize_shown = false;                       // §4 organiser shell active this build
    bool planet_map = false, map_picture = false;      // the planet map drawn / its land-map picture resolved
    uint32_t map_pads = 0, map_stacks = 0, map_shields = 0;
    uint32_t map_pulses = 0;  // #1001 planet-map pads drawn pulsing (the valid drop targets of the running drag)
    uint32_t ghosts = 0;  // #723 dragged pads drawn as their ghost (Should_Ghost)
    uint32_t drag_texts = 0;  // #763 the dragged pad's text drawn at the drag position (Should_Render_At_Drag_Pos)
    bool fleet_slots_shown = false;                    // slot ovals shown this build
    uint32_t empty_slots = 0, slot_highlights = 0;     // fleet_empty ovals drawn / mouse-over frames on slots
};

// [port] #593 the galactic build and selection clicks (component `component`, named `name`):
// an option is buyable when enabled, not production-disabled and not blocked (GalacticSim::can_enqueue); a left click on
// one that is not -> HudAction::BuildRefused (the GUI negative feedback, value = the block reason, unit = the type);
// a left click on a buyable one -> Production {type, planet}; a right click on it -> the Production cancel of that type
// at the planet; a queue entry's left click -> its Production cancel {queue, index}; an own fleet or unit pad ->
// HudAction::GalacticSelect of `ids`.
inline bool galactic_option_buyable(const GalacticBuildOption& o) {
    return o.enabled && !o.production_disabled && o.block == HudBuildOption::Block::None;
}
HudAction galactic_refused_action(int32_t component, const std::string& name, const GalacticBuildOption& o);
// #1124 (0x30a6d0 [H], galactic mode): a build pad's price colour. Below base_cost (a planet discount) green
// (0, 255, 0, 255), above (a markup) red (255, 0, 0, 255), else white (255, 255, 255, 200). `dimmed` (0x309af0: the queue is
// full or the population cap reached; never the funds) puts 128 in place of 255 in r, g, b.
Rgba8 galactic_price_color(int32_t cost, int32_t base_cost, bool dimmed);
// Appends the click's Production to `out` (planet 0 or a greyed option: nothing).
void galactic_option_click(const GalacticBuildOption& o, Button button, uint32_t planet, std::vector<commands::EventData>& out);
commands::EventData galactic_queue_cancel(const HudQueueEntry& q);
HudAction galactic_select_action(int32_t component, std::vector<uint32_t> ids, Button button, bool shift, bool ctrl);

// [port] positions for the galactic components when i_galactic_controls.alo / i_galactic_organize.alo are not loaded.
void apply_galactic_fallback_layout(const ComponentTable& table, const HudCanvas& canvas, HudLayout& layout);

class GalacticHud : private CommandBar {
public:
    GalacticHud() : CommandBar(Mode::Galactic) {}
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
    std::span<const GalacticShellVisibility> shell_visibility() const { return shell_vis_; }
    // [port: Gabriel] DPI-style UI scale (hud_canvas.hpp; 1 = 100 %, 0 = the original fitted canvas): takes effect on the
    // next resize().
    void set_ui_scale(float s) { canvas_.ui_scale = s > 0.0f ? s : 0.0f; }
    // #1030 (0x308890 [H]): the planet close-up pop-up's anchor, the planet_info component's position (canvas units) while
    // that button shows (organiser open, a planet selected, on its shell bone); nullopt otherwise.
    std::optional<Vec2f> planet_info_anchor() const;
    // ui2 t02 (FLASH_PRODUCTION_CHOICE, REWARDS 3.7): the b_Create_NN component of the build pad bound to a type, -1 when no
    // pad shows it this frame.
    int32_t build_component(uint16_t type_index) const {
        for (const PadSlot& p : pads_)
            if (p.component >= 0 && !p.is_queue && std::find(create_.begin(), create_.end(), p.component) != create_.end() &&
                p.option.type_index == type_index)
                return p.component;
        return -1;
    }
    void set_sfx_hook(HudSfxHook hook) { buttons_.set_sfx_hook(std::move(hook)); }

    void build(const GalacticHudFrame& frame);
    const GalacticHudStats& stats() const { return stats_; }
    // ui4 t12 (GALACTIC_DIALOGS §5.1.1): the build tab - false land (b_planet_tab, the start), true space (b_space_tab).
    // Clicks on b_space_tab / b_planet_tab / b_dial switch it (GUI_Dial_Switch_SFX on a change); planet selection keeps
    // it. set_build_tab is the same switch for the host (a loaded game, a story click).
    bool build_space_tab() const { return build_space_tab_; }
    void set_build_tab(bool space);
    // #1003 (§5.1.1: HUD +0x21ac is saved with the game, and galactic map setup 0x3d3200 / 0x2fd330 re-applies it with a
    // silent click): a loaded game's tab, without GUI_Dial_Switch_SFX. The next build() still forces the space tab on a
    // planet without an accessible surface.
    void restore_build_tab(bool space) { build_space_tab_ = space; }
    // the filter bits (kFilter*) of the b_filters0..3 toggles now on (the host feeds the hero bit back into the
    // fleet buttons' representative icon).
    uint32_t filter_bits() const;
    using CommandBar::hit_test;
    // Shell visibility the last build wants (i_main_organize, pending_battle_shell, story_pending_battle_shell); the host
    // applies it to its galactic ShellSet (only shells it loaded matter).
    // Selected planet (from the frame's planets) of the last build, -1 if none.
    int32_t selected_planet() const { return selected_; }

    // Clicks: build pads -> Production (type, planet), queue -> Production cancel, fleet / land pads ->
    // HudAction::GalacticSelect, planet_info -> HudAction::PlanetInfo, other buttons -> HudAction::Button.
    void update_input(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<commands::EventData>& out,
                      std::vector<HudAction>* actions = nullptr);
    // Fleet drag state (cursor choice: CursorContext::fleet_drag / drop_on_fleet / drop_on_planet / drop_valid).
    const GalacticDrag& drag() const { return drag_; }
    // #1775: ordinary pad positions are local to the campaign. Only lead changes enter the simulation.
    void clear_fleet_order() { organiser_.order.clear(); }
    void write_fleet_order(ByteWriter& w) const;
    bool read_fleet_order(ByteReader& r);
    void cancel_drag() {
        press_ = {};
        drag_ = {};
    }
    // A draggable pad of the last build (cursor CAN_GRAB).
    bool draggable(int32_t component) const;
    // #722 where the dragged pad's icon is drawn (canvas units): the cursor, or the Snap_Location component under it.
    Vec2f drag_icon_position() const;
    // Resolve the routed hover to a fleet or land stack. A covered or empty slot has no preview.
    uint32_t stack_under(int32_t component, float px, float py, bool& land) const;
    // #1030 (0x2f0af0 [H]): the planet whose map weather icon (g_weather, b_filters2) is under pixel (px, py) in the last
    // build, 0 = none. Its pop-up is the weather's: icon, Encyclopedia_Weather_Name, Encyclopedia_Weather_Info.
    uint32_t weather_under(float px, float py) const;
    // #724 (0x2e0c20 for g_corruption_icon [H]): the planet whose status-row corruption icon is under pixel (px, py) in the
    // last build, 0 = none.
    uint32_t corruption_under(float px, float py) const;
    // ui4 t07 (HUD_GAPS §2.2): what the encyclopedia pop-up of a hovered pad of the last build shows - a build pad or a
    // queue hologram: its type (object 0); an organiser or land-forces unit pad: its unit (the stack's first, type left
    // kNoSlotType for the host to look up). False for a fleet header, an empty pad and any other component.
    struct PadSubject {
        uint32_t object = 0;
        uint32_t type = kNoSlotType;
        // #1137: a build pad's price, the planet price the pad shows (GalacticBuildOption::cost, #1124), for its pop-up in
        // place of Build_Cost_Credits; -1 for the other pads.
        int32_t price = -1;
    };
    bool pad_subject(int32_t component, PadSubject& out) const;
    // The sell button is open for the structure of this Planet_structure_NN: the sell cursor (0x2f5c80).
    bool over_sale(int32_t component) const;
    // A selected group's move click targets the fleet slot. Other right presses on map stacks reach the world.
    bool takes_button(int32_t component, Button b) const;
    static constexpr int32_t kDragThresholdPx = 4;

private:
    void drag_update(const RoutedInput& routed, std::vector<commands::EventData>& out, bool& dropped, std::vector<HudAction>* actions);
    // Returns true for a valid drop, including a local reorder. out = nullptr is a dry run, which is what drag_.valid (the drop
    // highlight and cursor) is: the highlight can never disagree with the drop. `actions` takes a drop's HudAction (#455).
    bool drop(std::vector<commands::EventData>* out, std::vector<HudAction>* actions = nullptr);
    int32_t planet_at(float px, float py) const;
    void build_labels(const GalacticHudFrame& f);
    void build_planet_stacks(const GalacticPlanetInfo& p, Vec2f at, uint8_t alpha, Vec2f cursor, bool destination, bool landing);
    // #723 the dragged pad's ghost (docs/re/COMMAND_BAR_DRAG.md "Ghosting"): `count` = the pad's stack count.
    void ghost_dragged_pad(int32_t component, int32_t count, ButtonRuntime& r);
    void build_bar(const GalacticHudFrame& f);
    void fit_resource_row();  // #75 t04 (galactic_resource_row_fit)
    void build_radar(const GalacticHudFrame& f);
    void build_fleets(const GalacticHudFrame& f);
    void build_objectives(const GalacticHudFrame& f);
    void build_special_abilities(const GalacticHudFrame& f);
    void build_day_pips(const GalacticHudFrame& f);
    void build_battle_prompt(const GalacticHudFrame& f);
    void build_screen_text(const GalacticHudFrame& f);
    void build_planet_map(const GalacticHudFrame& f);  // ui4 t04
    bool map_drop(std::vector<commands::EventData>* out) const;
    std::u32string text_or(const char* key, std::u32string_view fallback) const;
    void text_at(int32_t component, std::u32string_view text, Vec2f anchor, uint32_t layer, uint8_t alpha = 255,
                 const Rgba8* color = nullptr, bool second_color = false, int32_t font = -1);

    GalacticHudStats stats_;
    int32_t selected_ = -1;
    uint32_t selected_id_ = 0;
    bool ctrl_ = false;  // #763 Ctrl held (update_input; HUD +0x21a9)
    // #767 (0x3095c0 / 0x350df0 [H]): units an organiser drop moved (their GUI record +0x30). The first pad that shows one
    // away from its source fleet scales up (Scale_Duration) and drops it. [port] (tier 1) An entry unseen for 5 s goes;
    // any organiser or land-force drop that sends a command records its units (retail's writers per row are [M]).
    struct PadPop {
        uint32_t unit = 0, from_fleet = 0;
        double since = 0.0;
    };
    std::vector<PadPop> pops_;
    double now_ = 0.0;
    // Component ids.
    int32_t name_ = -1, value_ = -1, control_ = -1, ground_ = -1, space_ = -1, conflict_ = -1, hero_ = -1, smuggler_ = -1,
            bounty_ = -1, ring_ = -1, credit_filter_ = -1;
    // b_filters0..3 and the extra planet-label components.
    int32_t filters_[4] = {-1, -1, -1, -1};
    int32_t ground_pips_ = -1, space_pips_ = -1, ground_icon_ = -1, land_fleet_text_ = -1;  // ui4 t10
    // the radar mapping of the last build (canvas centre / size, the fit; half 0 = none).
    Vec2f radar_at_{}, radar_size_{};
    GalacticRadarFit radar_fit_;
    // #1048: the blips of the last build (planet id, drawn rectangle), in draw order.
    struct RadarBlip {
        uint32_t planet = 0;
        Vec2f min{}, max{};
    };
    std::vector<RadarBlip> radar_blips_;
    // build tabs.
    int32_t space_tab_ = -1, planet_tab_ = -1, dial_ = -1, scroll_left_ = -1, scroll_right_ = -1;
    bool build_space_tab_ = false;
    bool land_tab_allowed_ = true;
    int32_t build_icon_ = -1, smuggled_ = -1, corruption_icon_ = -1, corruption_text_ = -1, enemy_hero_ = -1, weather_ = -1,
            ability_ = -1, credit_bar_ = -1;
    int32_t credits_ = -1, pop_ = -1, day_ = -1, planet_text_ = -1, income_ = -1, tech_ = -1, planet_info_ = -1;
    int32_t day_credits_ = -1, radar_ = -1, radar_blip_ = -1, radar_view_ = -1, movie_ = -1;
    int32_t planet_fleet_ = -1, planet_land_ = -1;
    int32_t obj_back_ = -1, obj_header_ = -1, obj_text_ = -1, obj_icon_ = -1, commandbar_ = -1, organize_ = -1;
    int32_t pause_ = -1;
    int32_t balance_pip_ = -1, map_shell_ = -1;
    // the planet map (map_shell components) and its state of the last build.
    bool map_open_ = false, map_foreign_ = false, map_surface_full_ = false;
    double map_pulse_start_ = -1.0;  // §4.6: when the valid drop pads started pulsing (the drag's first build), -1 none
    uint32_t map_planet_ = 0;
    int32_t map_window_ = -1, radar_adv_ = -1, map_name_ = -1, map_allegiance_ = -1, map_day_ = -1, map_income_ = -1,
            map_weather_ = -1, map_bonus_ = -1, map_back_ = -1, unit_cap_ = -1, building_cap_ = -1;
    std::vector<int32_t> map_build_pad_, map_unit_pad_, map_filters_, map_texts_;
    // §1 battle prompt / §2 holocron / §5.3 emblem.
    int32_t pending_shell_ = -1, story_pending_shell_ = -1, choice_text_ = -1, choice_left_ = -1, choice_right_ = -1,
            graph_left_ = -1, graph_right_ = -1, single_text_ = -1, single_button_ = -1;
    int32_t holocron_ = -1, allegiance_ = -1;
    bool paused_ = false;
    // g_special_ability rows of the last build (canvas rectangles).
    int32_t special_ = -1;
    struct AbilityRow {
        Vec2f min{}, max{};
        uint32_t planet = 0;
    };
    std::vector<AbilityRow> ability_rows_;
    std::vector<int32_t> build_pad_, create_, queue_, land_;
    std::vector<int32_t> structure_pad_;  // #1068 Planet_structure_00..08 (-1 = absent)
    std::vector<int32_t> garrison_pad_;   // #1083 Pad_00..09 (-1 = absent)
    // A transfer can be pending or rejected. Reserve a destination without losing the source position.
    using FleetOrder = std::map<std::pair<uint32_t, uint32_t>, uint32_t>;  // (fleet, unit) -> pad
    struct FleetStack {
        const GalacticFleet* fleet = nullptr;
        GalacticFleetSlot slot;
        std::vector<uint32_t> members;
    };
    struct FleetLayout {
        std::vector<FleetStack> arrange(std::span<const GalacticFleet* const> fleets, const GalacticFleet* lead_fleet,
                                        const GalacticFleetSlot* lead, size_t count) const;
        std::vector<std::vector<int32_t>> pads;  // q{n}_0001 .. q{n}_0406, grouped by pane
        FleetOrder order;
    };
    FleetLayout organiser_;

    std::vector<int32_t> pathfinder_;          // [fleet] the header pad q{n}_0000 (legacy docs/re/UI.md §7.4), -1 if absent
    std::vector<uint32_t> pane_leads_[3];      // #515: every lead unit of the pane's own fleets (cleared by a header-pad drop)
    bool lead_drop(int32_t over_component, std::vector<commands::EventData>* out) const;  // #515: a drop on a header pad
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
    };
    bool reorder_stack(const PadSlot& target, bool commit);
    void remember_transfer(const PadSlot& target, const GalacticOrganiserDrag& source);
    // [port: Gabriel] double click on an own organiser pad -> HudAction::Rename
    int32_t last_pad_click_ = -1;
    double last_pad_click_time_ = -1.0;
    int32_t last_pad_click_x_ = 0, last_pad_click_y_ = 0;
    std::vector<PadSlot> pads_;
    const PadSlot* pad_of(int32_t component) const;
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
        GalacticDropTarget target() const { return {GalacticDropTarget::Kind::Slot, fleet, enemy, false, planet, slot}; }
    };
    std::vector<StackHit> stack_hits_;
    // #1840 g_ground_sell: opened by a right click on an own unit's or structure's pad, closed by the sale, by the end of
    // the offer and by the cursor going away.
    struct SellPopup {
        int32_t component = -1;
        uint32_t object = 0;      // 0: closed
        std::optional<Vec2f> at;  // its centre, set by the first build
        bool enabled = false;     // drawn, and the offer may be taken
        std::vector<uint32_t> structures;  // GalacticHudFrame::structure_objects
        void open(uint32_t id) { object = id, at.reset(), enabled = false; }
        void close() { open(0); }
    };
    SellPopup sell_;
    uint32_t sell_target(int32_t component) const;  // the object a right click on this pad offers for sale, 0 none
    bool sell_click(const ButtonClick& k, std::vector<commands::EventData>& out);
    void build_sell(const GalacticHudFrame& f);
    struct WeatherHit {
        Vec2f min{}, max{};  // canvas
        uint32_t planet = 0;
    };
    std::vector<WeatherHit> weather_hits_;  // #1030 the map weather icons of the last build
    std::vector<WeatherHit> corruption_hits_;  // #724 the status-row corruption icons of the last build
    const StackHit* stack_at(int32_t component, float px, float py) const;  // pixel position
    StackHit pane_hit(const PadSlot& pad) const;
    // drag and drop
    GalacticDrag drag_;
    struct Press {  // the left button's press, a drag once the cursor has moved
        int32_t component = -1;
        Vec2f px{};
        StackHit stack;
    };
    Press press_;
    std::vector<GalacticPlanetScreen> planet_px_;
    // Fleet slots: the sim's state (GalacticPlanetStack::slot = galactic::FleetState::slot); the HUD keeps none of its own.
    bool slots_shown_ = false;
    std::vector<GalacticOrganiserDrag> slot_sources_;
    Button slot_order_button_ = Button::Right;
    Rgba8 empty_slot_color_{255, 255, 255, 255};  // GalacticHudFrame::empty_slot_color
    std::vector<int32_t> fleet_header_;  // q{n}_fleet
    // #75 t06 [port]: retail parks the q{n}_fleet bones below the screen (y -606 .. -815 in both organiser models), so the
    // header is drawn on the pane's tab, right of its "Fleet n" label: the label's right edge and centre line (canvas units),
    // recorded when the label is drawn.
    struct TabLabel {
        bool placed = false;
        float right = 0.0f, y = 0.0f;
    };
    TabLabel tab_label_[3];
    std::vector<int32_t> fleet_badge_;  // icon_fleet0{n}: the pane fleet's stealth (alternate 0) or raid (1) marker
};

}  // namespace alamo::ui
