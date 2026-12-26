// OI host (alamo_game): data-free feeds for the HUD widgets of legacy docs/re/HUD_GAPS.md, computed from sim state on the host
// side (presentation only, never read by the sim):
//   day_cycle_fraction / galactic_cycle_fraction   §4: the fiscal-cycle (income) timer behind the 10 day pips:
//                        (mode frame - cycle start frame) / round(30 x Fiscal_Cycle_Time_In_Secs), clamped 0..1; < 0
//                        (pips hidden) without a cycle length.
//   (the command-bar buttons of §5 / §9 are filled by TacticalHudFeed, tactical_hud_feed.hpp)
//   bombing_run_style    §9.4 / §9.5: the faction's Bombing_Run_Shadow_Blob_Material_Name and Bombing_Run_Blob_Size.
//   bombardment_style    #717: the bombardment pick's blob.
//   hardpoint_type_name  §1.5: HardPointType name of a combat HardpointKind (the reticle texture table key).
//   hardpoint_world      §1.3: a hard point's unit-local attachment offset (x forward, y left, z up) in world space.
//   galactic_hero_entries §3.2: the galactic hero roster of a player - named heroes with an Icon_Name on the map (one
//                        per type, full dial), then the player's named heroes being built (queue head: build fraction)
//                        or awaiting respawn (respawn list), at most `max_entries`.
//   conflict_units       GALACTIC_DIALOGS §1.3 / §3.1: one side's forces of a conflict - space: the player's fleets in
//                        orbit (fleet order, member order; carried ground companies included), then its starbase; land:
//                        the attacker's invading units (ConflictInfo::units), the defender's surface units.
//   battle_force_summary §1.3 commander graph of one side: icon = the first named hero's Icon_Name (its portrait), else the
//                        first unit with an icon (lead unit); units = live count; stacks = ceil(units / Ships_Per_Stack)
//                        capped at 5 (fleet_stacks_01..05; 0 = fleet_empty).
//   ar_result_magnitude  §3.1 / BATTLE_TRANSITIONS §4.1 step 4: the TEXT_AR_* magnitude (0 MAJOR, 1 REGULAR, 2 MINOR;
//                        ui::auto_resolve_text's argument) from the recorded combatant losses n_own / n_other of the
//                        viewpoint player: loss MAJOR n_own > 3 n_other, REGULAR n_own > n_other; win the same swapped.
//   is_named_hero        Is_Named_Hero of the type or of a company's first member.
//   galactic_build_options ui4 t02 (GALACTIC_DIALOGS §5.1, A2K_T01 §1): the galactic build pads of a player at a planet -
//                        GalacticSim::buildable in type order; cost = build_cost_for (planet / player price modifiers,
//                        corruption and tech-upgrade multipliers), block = can_enqueue's reason (galactic_build_block),
//                        queued = the player's entries of the type in the planet's two queues; empty unless the player owns
//                        the planet; space = not a land-tab type (§5.1.1: Build_Cost_Credits > 0 and a required
//                        ground base level or a ground structure). Const reads only.
//   droid_log_rows       ui4 t11 (P4_SIM_SYSTEMS §2.7.2): the three Droid Log rows of an advisor line shown in galactic mode -
//                        TEXT_LOG_CYCLE_01 with "##0" = the galactic cycle, the line's text, TEXT_HELP_SEPERATOR. There is no
//                        battle entry of its own (retail logs only shown advisor lines).
//   galactic_announcement ui4 t08: the local player's Factions.xml announcer tag for one galactic event, nullptr none -
//                        PlanetOwnerChanged: SFXEvent_Planet_Gained_Control when the local player gains a planet ("plays anytime
//                        control is gained"), _Lost_Control when another player takes it from the local player (XML comments);
//                        CorruptionChanged: SFXEvent_Planet_Corrupted (a type set) / SFXEvent_Corruption_Removed (cleared) when
//                        the local player owns the planet or is the corrupter (GALACTIC_REVEAL_CORRUPTION §4.4 step 4 [H]);
//                        FleetDeparted: SFXEvent_Enemy_Fleet_Approaching_Planet when a hostile fleet that is not all galactic-
//                        stealthed sets off towards a planet of the local player that has a local fleet in orbit (ui4 t11,
//                        P4_SIM_SYSTEMS §2.7.3; the 5 s limit and the advisor line are the host's); LandInvade:
//                        SFXEvent_Land_Invasion_Commencing for every Land_Invade of the local player (#999, §2.7.3 [H]).
//   fleet_drag_route     ui4 t06 (GALAXY_MAP_PRESENTATION §2.2, 0x3da30 [H]): the planets (origin first) of the grey preview
//                        line while the local player drags fleet object `fleet_id` onto planet `target`: the fleet path
//                        finder from the fleet's orbit planet with the preview's request flags - unknown / neutral (0),
//                        enemy owned (1) and skip-danger (2) only for a galactically hidden fleet (0x3a9760), flags 3 / 4
//                        set [H]; flag 0 is also set for a local faction with Is_Neutral (never a playable one) [port: not
//                        read]. Empty when the fleet is not orbiting, target is its planet, or there is no path.
//   galactic_build_block a can_enqueue RejectReason as a pad block: QueueFull, the population cap, CannotAfford (Funds),
//                        anything else Prerequisite (greyed, no tooltip [port]); None stays None.
// Needs engine/ui's alamo_ui_hud (ALAMO_GAME_HAVE_CONTROLS).
#pragma once
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "alamo/ui/hud_markers.hpp"
#include "alamo/ui/hud_panels.hpp"
#include "alamo/ui/tactical_hud.hpp"

namespace alamo::game {

float day_cycle_fraction(int32_t mode_frame, int32_t cycle_start, int32_t cycle_frames);
float galactic_cycle_fraction(const galactic::GalacticSim& g);

// The galactic pending-battle prompt (GALACTIC_DIALOGS §1), from retail's state machines 0x2b92e0 / 0x2b76a0 and the
// banner 0x3ca480 (#472: docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md t14 [H]), by the advanced options' auto-resolve option:
// - "always" (0): resolve without asking;
// - "never" (1): both buttons (the banner ignores the option; "never" only skips the overrun check);
// - "overwhelming odds" (3): ask, and after `vote_timeout_s` (AutoResolveVoteDefaultTimeOut) of wall clock take the
//   default, auto-resolve unless `vote_default_tactical` (AutoResolveVoteDefaultToTactical) [port: on the banner, not
//   retail's IDD_MP_VOTE_DIALOG];
// - "ask" (2) / no game options (a load, a skirmish): ask.
// A story-locked battle (Begin only) is never answered by the rule. The profile's IDC_AUTORESOLVE acts earlier, in the
// ConflictManager's Decide (ConflictConfig::always_auto_resolve, #467).
struct BattlePromptRule {
    bool auto_now = false;     // answer Auto-Resolve at once
    float timeout_s = 0.0f;    // > 0: answer by itself after this many seconds
    bool timeout_auto = true;  // that answer: Auto-Resolve, else Begin
};
BattlePromptRule battle_prompt_rule(bool story_locked, bool game_options, int32_t option, float vote_timeout_s,
                                    bool vote_default_tactical);
// 0x317d00: the button icon by the local faction's name - Rebel 0, Empire 1, Underworld 2, any other 3 [M: the HUD strings
// it compares with].
int32_t space_weapon_faction_icon(std::string_view faction);
// #997 (docs/re/HOLOCRON_CHART_PLAYERS.md, 0x970b0): the Holocron data chart's players from each player's faction name
// (player order) - for the factions Rebel, Empire, Underworld in that order (case-insensitive), the first player of that
// faction; a faction without a player has no line. Every other faction (Neutral, Hutts, Pirates) is never charted.
std::vector<int32_t> holocron_chart_players(std::span<const std::string_view> player_factions);
// 0x2ad280 [H]: the aim pointer, POINTER_ATTACK_WITH_SPECIAL_WEAPON_<n>, from the weapon type's
// Special_Weapon_Target_Action_Index: negative -> 0, capped at 2. A station aims with 0.
int32_t special_weapon_pointer_index(int32_t target_action_index);

struct BombingRunStyle {
    std::string blob_material;   // Bombing_Run_Shadow_Blob_Material_Name ("" = no blob: targeting stays on without one)
    float blob_size = 100.0f;    // Bombing_Run_Blob_Size: the square's full side (DECORATIONS §3.2)
};
BombingRunStyle bombing_run_style(const galactic::FactionRules& faction);
// #717 0x2e7bc0 / 0x30c3b0 [H]: the orbital-bombardment pick's blob, Bombardment_Shadow_Blob_Material_Name with a full side
// of 2 x Bombardment_Blob_Size (the bombing run's side is its blob size itself); no Bombardment_Blob_Size: 100.
BombingRunStyle bombardment_style(const galactic::FactionRules& faction);
// #1280 the land ability rings (docs/re/ABILITY_RANGE_RINGS.md): the local faction's two ground blobs while an ability is
// aimed - the range ring round the user (Land_Ability_Targeting_Range_Overlay_*) and the area ring under the cursor
// (Land_Area_Effect_Range_Overlay_*). [port] a missing tag: no material (no ring), white, scale 1.
struct AbilityRingStyle {
    std::string range_material, area_material;  // *_Material_Name (ShadowBlobMaterials)
    ui::Rgba8 range_color{}, area_color{};      // *_RGBA (FoC 255,255,64,128 / 128,255,128,128), intensity 1
    float range_scale = 1.0f, area_scale = 1.0f;  // *_Scale_Factor (FoC 1.2)
};
AbilityRingStyle ability_ring_style(const galactic::FactionRules& faction);
// The ability types whose land ground pick starts the rings (0x346ea0 / 0x307190 / 0x2e0570 -> 0x2e0920 -> the
// controller's +0x2868 start 0x37ae0 [H]): BARRAGE, JET_PACK, DISTRACT, FOW_REVEAL_PING, WEAKEN_ENEMY,
// FIRE_LOBBING_SUPERWEAPON, RADIOACTIVE_CONTAMINATE, PROXIMITY_MINES, BUZZ_DROIDS, SUMMON, CORRUPT_SYSTEMS.
bool ability_shows_rings(uint8_t ability_type);
struct AbilityRing {
    ui::Vec3 center{};
    float half_size = 0.0f;  // the square's side is 2 x half_size
    std::string material;
    ui::Rgba8 color{};
};
// 0x35280 / 0x2ee40 [H]: the range ring at `user`, side 2 x Effective_Radius x range_scale; the area ring at `cursor`
// (have_cursor: the ground point exists), side 2 x Area_Effect_Decal_Distance x area_scale. A ring with a radius <= 0
// or no material is left out. Range ring first.
std::vector<AbilityRing> ability_rings(const AbilityRingStyle& style, float effective_radius, float area_distance,
                                       ui::Vec3 user, bool have_cursor, ui::Vec3 cursor);
const char* hardpoint_type_name(uint8_t kind);
ui::Vec3 hardpoint_world(ui::Vec3 position, ui::Vec3 facing, ui::Vec3 offset);

// `icon(type)` = the type's Icon_Name ("" = no slot); `selection` = selected object ids (ascending).
// GALAXY_MAP_PRESENTATION §4: `ranking(type)` = the type's Ranking_In_Category (null: 0) fills HeroEntry::ranking;
// HeroEntry::ranking / type_name come from hero_bar_type(type), not the *_Team type (FIXPASS_GALACTIC §2.4, capture C3);
// ui::sort_hero_entries orders them.
std::vector<ui::HeroEntry> galactic_hero_entries(const galactic::GalacticSim& g, int32_t player,
                                                 const std::function<std::string(uint32_t type)>& icon,
                                                 std::span<const uint32_t> selection, size_t max_entries = 11,
                                                 const std::function<int32_t(uint32_t type)>& ranking = {});
std::vector<ui::HeroEntry> galactic_hero_entries(const render::GalacticPanelSnapshot& snap,
                                                 const std::function<std::string(uint32_t type)>& icon,
                                                 std::span<const uint32_t> selection, size_t max_entries = 11,
                                                 const std::function<int32_t(uint32_t type)>& ranking = {});

bool is_named_hero(const galactic::GalacticSim& g, uint32_t type);

// FIXPASS_GALACTIC §2.4 (capture C3): the type a hero bar entry stands for. A company = its Company_Transport_Unit when that
// is a named hero (Han_Solo_Team -> Millennium_Falcon), else its first Company_Units member when that is one
// (Boba_Fett_Team -> Boba_Fett, its Slave_I is not named); any other type = itself.
uint32_t hero_bar_type(const galactic::GalacticRules& rules, uint32_t type);

std::vector<objects::ObjectHandle> conflict_units(const galactic::GalacticSim& g, const galactic::ConflictInfo& c, int32_t player);

struct BattleForceSummary {
    std::string icon;       // "" = no icon
    bool hero = false;      // icon is a named hero's
    uint32_t units = 0;
    uint32_t stacks = 0;    // 0..5
};
BattleForceSummary battle_force_summary(const galactic::GalacticSim& g, std::span<const objects::ObjectHandle> units,
                                        const std::function<std::string(uint32_t type)>& icon, uint32_t ships_per_stack);

// mcx4 t14 (MCX4_T14_RE_ANSWERS "Faction.Infantry_Icon_Name family", commander icons 0x3df8b0): the Faction field that
// gives a battle-pending side without a hero portrait its icon: Infantry_Icon_Name in a land battle, Fighter_Icon_Name
// in a space battle.
std::string_view commander_icon_tag(bool land);
// The side's icon: the hero's when `s.hero`, else the faction icon, else ([port]) the lead unit's.
void apply_commander_icon(BattleForceSummary& s, std::string_view faction_icon);

int32_t ar_result_magnitude(bool win, uint32_t n_own, uint32_t n_other);

ui::HudBuildOption::Block galactic_build_block(commands::RejectReason why);
const char* galactic_announcement(const galactic::GalacticSim& g, const galactic::GalacticEvent& e, int32_t local_player);
std::vector<std::u32string> droid_log_rows(std::u32string_view day_text, int32_t cycle, std::u32string_view text, std::u32string_view separator);
std::vector<PlanetIndex> fleet_drag_route(const galactic::GalacticSim& g, int32_t local_player, uint32_t fleet_id, PlanetIndex target);
// #1022 (0x3d5050 [H]): the local player's slot-0 consolidation at a planet. Every fleet of `local_player` in orbit slot 0
// there (orbit order, 0x3f9370) after the first merges into the first: one FleetManagement merge (op 3, all units) each.
// Retail queues these on a zoom into the planet (0x3e4660 / 0x3e49f0) and on a close-up orbit-button drag or move.
std::vector<commands::EventData> slot0_consolidation(const galactic::GalacticSim& g, int32_t local_player, PlanetIndex planet);
// #459 (docs/re/HOLOCRON_SUMMARY_SORT.md "Key 8 and the Upgrades icons", 0x10b0f0 / 0x11c020 [H]): a planet's Holocron
// Upgrades values. `count` = sort key 8 (every record, no owner filter); `types` = the first 8 records' types, for the
// IDC_HERO<row>_ICON0..7 icons.
struct UpgradeColumn {
    size_t count = 0;
    std::vector<uint32_t> types;
};
UpgradeColumn upgrade_column(std::span<const galactic::PersistedUpgradeObject> records);
// #471 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md "t13", header 0x2eb070, slot 0x2efb40, land 0x2f25a0, cell 0x3095c0 [H]): the
// galactic fleet / land tooltip summary. One group per type of the hovered stack (its count, Population_Value, Icon_Name,
// whether the type is known to the local player, whether the unit is stealthed).
struct FleetTooltipGroup {
    uint32_t count = 0;
    int32_t pop = 0;
    std::string icon;
    bool known = true;
    bool stealth = false;
};
struct FleetTooltipCell {
    std::string icon;   // Icon_Name; i_button_unknown.tga unknown, i_button_temporary.tga without an icon
    std::string label;  // "x%d" when the count is 2 or more, else ""
    bool stealth = false;  // the i_icon_stealth.tga overlay
};
struct FleetTooltip {
    std::string title;                // TEXT_{GOOD|EVIL|CORRUPT|PIRATE}_{SPACE_FLEET|LAND_GARRISON}
    int32_t total = 0;                // sum of pop x count (drawn gold on e_topbar)
    std::vector<std::string> badges;  // TEXT_RAID_FLEET, TEXT_STEALTH_FLEET (space only), shown joined with ", "
    std::vector<FleetTooltipCell> cells;
};
// The title follows the owner faction (space_weapon_faction_icon: Rebel GOOD, Empire EVIL, Underworld CORRUPT, any other
// PIRATE [M]). `all_raid` / `all_stealth`: every fleet of the stack is a raid / stealthed fleet.
FleetTooltip fleet_tooltip_summary(std::string_view owner_faction, bool land, std::span<const FleetTooltipGroup> groups, bool all_raid,
                                   bool all_stealth);
// The live fleet whose fleet object has id `fleet_id` (a map stack's GalacticPlanetStack::fleet), nullptr when none.
const galactic::FleetState* fleet_by_id(const galactic::GalacticSim& g, uint32_t fleet_id);
std::vector<objects::ObjectHandle> fleet_preview_units(const galactic::GalacticSim& g, int32_t me, const galactic::FleetState& fleet);
std::vector<const render::GalacticFleetPanelSnap::MemberEntry*> fleet_preview_members(
    const render::GalacticPanelSnapshot& snap, const render::GalacticFleetPanelSnap::FleetEntry& fleet);
// #455 (docs/re/GALACTIC_ABILITY_ROWS.md "The kind and its label"): the two kinds the row rule names.
inline constexpr int32_t kAbilityKindRaid = 0, kAbilityKindDestroyPlanet = 6;
// #455 (0x3eb200 [H]): the row rule on the classified member's slot. `live` = the group's live objects, `gated` = the
// planet's story kNoAbilities gate (0x4470b0 [H]): none when gated, only kAbilityKindDestroyPlanet for more than one
// object, then `raid` gives kAbilityKindRaid (TEXT_ABILITY_SLOT_RAID).
galactic::ActivatedAbilitySlot drag_row_slot(galactic::ActivatedAbilitySlot member, size_t live, bool gated, bool raid);
// #455 (docs/re/GALACTIC_ABILITY_ROWS.md "The kind and its label" / "The row", 0x3d2020 / 0x3eb200 [H]): the
// g_special_ability row of a dragged group at `target`. The group's live member with the lowest Ranking_In_Category
// (`ranking`, null: 0; the first on a tie) is classified (activated_ability_slot_of), then drag_row_slot applies (`raid`:
// the caller's raid test, 0x2e6020 [M]). `member` = the classified object.
struct DragAbilitySlot {
    galactic::ActivatedAbilitySlot slot;
    objects::ObjectHandle member;
};
DragAbilitySlot drag_ability_slot(const galactic::GalacticSim& g, std::span<const objects::ObjectHandle> group, PlanetIndex target,
                                  const std::function<int32_t(uint32_t type)>& ranking, bool raid);
// mcx4 t14 (GALACTIC_DIALOGS §5.1.1, 0x3145c0 step 1 [H]): a type is listed on the galactic build bar only when one of
// its Build_Tab_Land_Units / _Space_Units / _Special_Structures / _Heroes / _Outpost / _Space_Station flags is set
// (`flag(tag)` = the type's boolean); the flag does not choose the tab.
bool galactic_build_listed(const std::function<bool(std::string_view)>& flag);
// mcx4 t14 (MCX4_T14_RE_ANSWERS "GameObjectType.MP_Encyclopedia_Text", 0x2de200 [H]): the type tag whose text ids fill
// the encyclopedia description. In a tactical game without a galactic parent (skirmish) a type with a non-empty
// MP_Encyclopedia_Text uses it in place of Encyclopedia_Text; campaign battles and the galactic map keep the latter.
std::string_view encyclopedia_text_tag(bool skirmish_battle, bool has_mp_text);
// #726 (pop-up builder 0x2f15d0: description 0x2de200, then 0x2ec250 [H]): the text ids of the encyclopedia description
// lines in order: each word of the description tag's value (`text_ids`), then the type's Hero_Ability id when it is not
// empty (vanilla has only an empty <Hero_Ability />, so the line shows for mod values).
std::vector<std::string> encyclopedia_text_ids(std::string_view text_ids, std::string_view hero_ability);
// mcx4 t14 (victory declare 0x343b90 -> banner 0x365150; MCX4_T14_RE_ANSWERS "GameConstants.Win_Lose_Message_Font"):
// the banner's text id when a tactical victory of type 0x0b..0x16 is declared (not silent): `local_side_won` = the
// local player is the winner or not hostile to it -> TEXT_WIN_TACTICAL, else TEXT_LOSE_TACTICAL; in a corruption
// mission the _CORRUPTION_MISSION texts.
std::string_view win_lose_banner_text(bool local_side_won, bool corruption_mission);
// #725 (story reward START_MOVIE 0x456970 -> 0x28bc10 [H]): the full-screen movie plays only when DISABLE_MOVIES is off
// and GameConstants PlayModeSwitchMovies is set (retail default Yes); otherwise nothing plays [port: MOVIE_DONE at once].
bool start_movie_plays(bool movies_disabled, bool play_mode_switch_movies);
// mcx4 t14 (MCX4_T14_RE_ANSWERS "GameObjectType.Show_Hero_Head family", tactical HUD 0x318720): an object qualifies for
// the battle hero roster (hero head) when its type is a named hero or has Show_Hero_Head.
constexpr bool shows_hero_head(bool named_hero, bool show_hero_head) { return named_hero || show_hero_head; }
// mcx4 t14 (MCX4_T14_RE_ANSWERS "Faction.Victory_Text family", game over screen 0x92bb0): the local faction's text key
// (Victory_Text on a win, Defeat_Text on a loss) and image (Land_ / Space_Win_Image on a win, _Lose_Image on a loss; land
// or space picked 50 / 50 by the UI random, `pick_land`). A missing land / space image falls back to the other one [port].
// mcx4 t14 (MCX4_T14_RE_ANSWERS "GameObjectType.Encyclopedia_Weather_Name family", 0x2f0af0 from the galactic tooltip
// 0x2e0c20): the text ids of the planet pop-up's weather name and weather info lines (the first word of each field,
// "" = no line).
struct WeatherLines {
    std::string_view name, info;
};
WeatherLines planet_weather_lines(std::string_view name_field, std::string_view info_field);
// mcx4 t14 (MCX4_T14_RE_ANSWERS "GameConstants.Corruption_Choice_Name family", choice menu 0x3c6eb0, getters
// 0x2c7c30 / 0x2c7c50 / 0x2c7bf0 / 0x2c7c70): the GameConstants lists indexed by corruption type (whitespace / comma
// separated): the choice button icon, the name and benefit text ids and the mission requirement icon.
struct CorruptionChoiceArt {
    std::vector<std::string> icon, name, benefit, requirement_icon;
    std::vector<std::string> encyclopedia;  // #724: Corruption_Choice_Encyclopedia (getter 0x2c7c10), set by the host
    // #724: Corruption_Planet_Icon_Encyclopedia_Name / _Desc (getters 0x2c7d60 / 0x2c7d40), set by the host
    std::vector<std::string> planet_name, planet_desc;
    // #724: Corruption_Encyclopedia_Header / _Backdrop / _Money_Icon / _Complete / _Incomplete / _Left_Edge / _Spacing
    // (0x2ed780 [H]), set by the host. [port] 101 / 50 when the XML has no value (FoC's values).
    std::string enc_header, enc_backdrop, enc_money, enc_complete, enc_incomplete;
    float enc_left_edge = 101.0f, enc_spacing = 50.0f;
    static CorruptionChoiceArt from(std::string_view icon, std::string_view name, std::string_view benefit,
                                    std::string_view requirement_icon);
    static std::string_view at(const std::vector<std::string>& list, int32_t type);  // "" past the list (as the getters)
};
// #724 (droid log fill 0x9db60 [H], docs/re/DROID_LOG.md): the legend rows of the Droid Log from the GameConstants lists
// Planet_Ability_Icon_Names / _Text_IDs (whitespace / comma separated) and Planet_Ability_RGBs (three ints per row). There
// are min(#icons, #texts) rows; row i is tinted (RGBs[3i], RGBs[3i+1], RGBs[3i+2], 255). [port] retail indexes RGBs
// without a bounds check; a component past the list reads 255 here (white).
struct PlanetAbilityRow {
    std::string icon, text_id;
    ui::Rgba8 color{255, 255, 255, 255};
};
std::vector<PlanetAbilityRow> planet_ability_legend(std::string_view icons, std::string_view text_ids, std::string_view rgbs);
// #724 (galactic tooltip 0x2e0c20 for corrupt_button_icon_a/b/c [H]): the corruption choice button's pop-up - icon =
// Corruption_Mission_Requirement_Icon_Name[type], title = Corruption_Choice_Name[type], body = the planet type's
// Corruption_N_Mission_Briefing text id, else Corruption_Choice_Encyclopedia[type]. Ids, not localised.
struct CorruptionChoiceTip {
    std::string_view icon, title_id, body_id;
};
CorruptionChoiceTip corruption_choice_tip(const CorruptionChoiceArt& art, int32_t type, std::string_view mission_briefing);
// #724 (0x2e0c20 for g_corruption_icon, HUD id 0x20c [H]): a corrupted planet's corruption icon pop-up (type >= 0) - icon =
// Corruption_Mission_Requirement_Icon_Name[type], title = Corruption_Planet_Icon_Encyclopedia_Name[type], body =
// Corruption_Planet_Icon_Encyclopedia_Desc[type]. type < 0 (an uncorrupted planet seen by a Benefits_From_Corruption
// faction): icon = Corruption_Mission_Requirement_Icon_Name[9], title TEXT_CORRUPTION_ENCYCLOPEDIA_TITLE, no body (the
// requirements list 0x2ed780 follows).
CorruptionChoiceTip corruption_icon_tip(const CorruptionChoiceArt& art, int32_t type);
// #724 (planet pop-up 0x2e2910 [H]): the subtitle of a corrupted planet seen by a faction without
// Benefits_From_Corruption - Corruption_Planet_Icon_Encyclopedia_Name[type], else TEXT_ENCYCLOPEDIA_PLANET_CORRUPTED.
std::string_view corrupted_planet_subtitle(const CorruptionChoiceArt& art, int32_t type);
// #724 (corruption requirements pop-up 0x2ed780 [H]): one choice's row - the choice icon
// (Corruption_Mission_Requirement_Icon_Name[type]); the money icon with the cost ("%d", unmet = red text when the cost is
// above the credits); with a required mission type, its requirement icon and "have/need"; with a required unit, its
// icon and "min(have, need)/need"; with required planets, requirement icon [8] and "n/1" (n = 1 once met); complete =
// every item met.
struct CorruptionReqInput {
    int32_t type = -1;
    int32_t cost = 0;
    float credits = 0.0f;
    int32_t mission_type = -1, mission_have = 0, mission_need = 0;
    std::string unit_icon;
    int32_t units_have = 0, units_need = 0;
    int32_t planets_have = 0, planets_need = 0;
};
ui::EncyclopediaEntry::ReqRow corruption_req_row(const CorruptionChoiceArt& art, const CorruptionReqInput& in);
// mcx4 t14 (MCX4_T14_RE_ANSWERS "GameObjectType.End_Control_Transition_Radar_Event", capture complete 0x500e30): a
// capture point whose owner changed raises the type's radar event for a local listener friendly to the old or the new
// owner.
constexpr bool control_transition_ping(int32_t old_owner, int32_t new_owner, bool friendly_old, bool friendly_new) {
    return old_owner != new_owner && (friendly_old || friendly_new);
}
// mcx4 t14 (MCX4_PRES_RE_ANSWERS_2 Q1.3 / Q1.4): the countdown column's numbers, written after the label. Retreat timer
// 0x3ce60: " %03d.%03d" of the seconds left (whole seconds, then the fraction x 1000 truncated). Build timer 0x3d2b0:
// " %02d:%02d" of (r + 1) / 60 and (r + 1) mod 60, r = (int)remaining seconds.
std::string retreat_countdown_number(float seconds);
std::string build_countdown_clock(float remaining);
// #725 (campaign score dialog 0x92bb0, play chain 0x94340 / 0x942f0 / 0x942b0 [H]): the campaign-end movies, from the
// WINNER's faction. With the story's ENABLE_CAMPAIGN_VICTORY_MOVIE gate off every name is empty. Otherwise the win movie
// is Superweapon_Win_Movie for victory kinds 3 / 6 / 7 (the superweapon victories) and Generic_Win_Movie for the rest.
struct CampaignEndMovies {
    std::string_view win, finale, finale2, post_credits;
};
CampaignEndMovies campaign_end_movies(bool gate, uint8_t victory_kind, std::string_view superweapon_win,
                                      std::string_view generic_win, std::string_view finale, std::string_view finale2,
                                      std::string_view post_credits);
// The order they play in, each when its predecessor ends: win, Finale_Movie, Finale_Movie_2 (empty names skipped, as an
// unknown name calls its callback at once), then "Credits" looping (`loop`), then Post_Credits_Movie once the movie player
// is done [M: retail plays it when the player finishes; the port when the Credits loop is skipped]. The chain ends in
// Credits even with the gate off (0x942b0 by the code path [M]).
struct CampaignEndMovie {
    std::string name;
    bool loop = false;
};
std::vector<CampaignEndMovie> campaign_end_movie_chain(const CampaignEndMovies& m);
struct GameOverArt {
    std::string_view text_key, image;
};
// #470 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md t12 [H]): the image draw 0x1ffb40(0, 1) on the UI random: 0 picks Space,
// 1 picks Land.
inline bool game_over_pick_land(int32_t draw) { return draw != 0; }
// #470 (0x92bb0 [H]): a campaign score efficiency, (int)(stat * 100) (cvttsd2si: NaN -> INT_MIN) clamped to 0..100.
int32_t score_efficiency_percent(double stat);
GameOverArt game_over_art(bool victory, bool pick_land, std::string_view victory_text, std::string_view defeat_text,
                          std::string_view land_win, std::string_view space_win, std::string_view land_lose,
                          std::string_view space_lose);
// mcx4 t13 (MCX4_T13_RE_ANSWERS "Movie.SFXEvent_Frame family", Bink tick 0x44dea0 [H]): the movie cue list entry that
// fires in a step from Bink frame `prev` to `now`: the first entry in XML order whose frame lies in (prev, now], -1 when
// none (one cue per list per step).
int32_t movie_frame_cue(std::span<const int64_t> frames, int64_t prev, int64_t now);
// `icon(type)` = the type's Icon_Name.
std::vector<ui::GalacticBuildOption> galactic_build_options(const galactic::GalacticSim& g, int32_t player, PlanetIndex planet,
                                                            const std::function<std::string(uint32_t type)>& icon);
std::vector<ui::GalacticBuildOption> galactic_build_options(const render::GalacticPanelSnapshot& snap, PlanetIndex planet,
                                                            const std::function<std::string(uint32_t type)>& icon);

// #1125: the production a paused player ordered, previewed. Retail runs a build pad's order at once, paused or not
// (0x3caae0 -> ProductionEventClass -> 0x3fff70 takes the credits and queues the item); here the orders wait in the
// command scheduler for the first tick after unpause (the save / replay contract: no tick runs while paused), and the HUD
// shows their outcome at once. paused_production walks `orders` (GameSession::pending_orders, drain order) over the sim's
// queues as enqueue() / cancel() will: a buy passes can_enqueue and then the queue length (humans: Max_Build_Queue),
// the structure slots (step 18), the population room and the credits (not pay-as-you-go) with the earlier orders
// counted; a cancel removes an entry of `player` (an order's or a real one, refunded as cancel() does).
struct PausedQueueEntry {
    uint32_t type = 0;
    int32_t player = -1;
    bool pending = false;     // an order's item, not in the sim yet
    int32_t real_index = -1;  // the sim queue's index of a real entry
    float cost = 0.0f;        // an order's price (refunded by a cancel of it)
};
struct PausedProduction {
    float credits = 0.0f;  // the player's credits after the orders
    int32_t population = 0;  // the orders' population (added to the used count)
    std::vector<PlanetIndex> planets;                                // planets an order changed
    std::vector<std::array<std::vector<PausedQueueEntry>, 2>> queues;  // per planet: space, ground queue
    const std::array<std::vector<PausedQueueEntry>, 2>* at(PlanetIndex planet) const;
};
PausedProduction paused_production(const galactic::GalacticSim& g, int32_t player, std::span<const commands::EventData> orders);
PausedProduction paused_production(const render::GalacticPanelSnapshot& snap, const galactic::GalacticRules& rules,
                                   std::span<const commands::EventData> orders);
// The build pads at `planet` with the preview: queued counts, QueueFull / Funds blocks, and the structure options whose
// slots the ordered structures fill leave the bar (as buildable() drops them).
void apply_paused_production(const PausedProduction& pp, const galactic::GalacticSim& g, int32_t player, PlanetIndex planet,
                             std::vector<ui::GalacticBuildOption>& options);
void apply_paused_production(const PausedProduction& pp, const render::GalacticPanelSnapshot& snap,
                             const galactic::GalacticRules& rules, PlanetIndex planet,
                             std::vector<ui::GalacticBuildOption>& options);

// #1840: `snap` as it will be once the paused player's sales among `orders` ran (retail sells at once, paused or not):
// the sold objects gone, their refunds and population counted. Null when no order sells anything.
std::shared_ptr<const render::GalacticPanelSnapshot> paused_sales(const render::GalacticPanelSnapshot& snap,
                                                                  const galactic::GalacticRules& rules,
                                                                  std::span<const commands::EventData> orders);

// #1243, 0x3d18f0 [H] (docs/re/stored_gameobject_rows.md): the g_planet_fleet Icon_Alternate index of an object.
//   galactic_faction_emblem  by the owner faction's name against GameConstants: Good_Side_Name 0, Evil_Side_Name 1,
//                            "Pirate" 2, Corrupt_Side_Name 3, any other faction 4 (FoC: Rebel, Empire, Pirates,
//                            Underworld). [M] whether "Pirate" or "Pirates" is compared: both are taken. [port] the
//                            0x432e20 behaviour-4 test that can give 5 is not ported.
//   galactic_fleet_emblem    the first direct member (0x3965f0 with nested = 0: not the units inside a transport) whose
//                            type's Galactic_Fleet_Override_Icon_Index is not -1 gives the index (FoC: Death_Star 4);
//                            otherwise `faction_emblem`.
int32_t galactic_faction_emblem(std::string_view faction, const galactic::EconomyConstants& constants);
int32_t galactic_fleet_emblem(const objects::GameObjectTypes& types, std::span<const objects::TypeIndex> members,
                              int32_t faction_emblem);

}  // namespace alamo::game
#endif
