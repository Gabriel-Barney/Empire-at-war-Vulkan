// S4 "Story & campaign events": the campaign side of the story system in the G0 host.
//
// A StorySession belongs to one game session of a SimHost (SimHost::start_story). It owns
//   * one engine/lua StoryModel per plot set (TheStoryMode::Load_Plots loads one plot set per
//     faction, legacy docs/re/MAIN_LOOP.md 5.2): the campaign's Rebel / Empire / Underworld_Story_Name, then its
//     <Story_Name> pairs (campaign_plot_sets), and one lua::StoryTable over the galactic sets (legacy docs/re/STORY.md
//     §2.4: the original keeps every player's plots in one table per mode, so Get_Story_Plot, STORY_ELEMENT,
//     TRIGGER_EVENT and Lua Story_Event reach every set; fires in other sets are logged with the caller's cause);
//   * one LuaVm per plot that has a <Lua_Script> (the original's LuaScriptClass = one lua_State per
//     script, legacy docs/re/SUBSYSTEMS.md "lua_script"): Lua globals of two factions' story scripts never share a
//     state. Every VM of the session is created, serviced and destroyed on the sim thread;
//   * the game-side trigger stream: the GalacticSim's S4 events (galactic_events.hpp, drained once
//     per tick) plus host events (tactical mode pushed / popped), stamped with the global frame and
//     their index in the stream, translated to story terms (planet / type / faction names).
//
// Load order at start_story (after Start_Game + galaxy + starting forces; MAIN_LOOP 5.2 loads the plots
// between the galaxy build and the player setup, which is not observable: loading fires nothing):
//   for each plot set in player-list order: StoryModel::load_plots; then for each plot with a
//   <Lua_Script>, in plot order: new LuaVm (host = galactic primary store, object types, the session's
//   GameRandom, the host's FileProvider), attach_story, require(<script>), Base_Definitions(),
//   Create_Thread("main") (PGBase.lua / PGStateMachine.lua: main = Process_States), then ONE resume of the
//   script's threads at load (q6 [port reading], start_threads_at_load): PGStoryMode's state machine reaches its first
//   state's PumpEvents before any story event can fire. Story_Event_Trigger only switches state when
//   CurrentState == NextState, i.e. after main's first resume; the frame-1 STORY_ELAPSED dispatch (T9 step 2) comes
//   before the first T9 Lua service (step 3), and about 60 shipped FoC plots (most tactical missions: <Mission>_Begin,
//   prereq-less STORY_ELAPSED 0, a StoryModeEvents state) plus Thrawn's Revenge's start
//   events (Zoom_Zoom, Trigger_Determine_Faction) need that event to reach the state machine.
//   Not a Service: the first T9 still services the script (no LastService / rate change).
//   Then the load-time story pass (legacy docs/re/A2I_T01_FRAME_ORDER.md §6; retail L10 Player::Set_Tech_Level raises STORY_TECH_LEVEL
//   synchronously inside the campaign load): story clock at frame 0 / time 0, not paused; for each player in player-index
//   order, STORY_TECH_LEVEL with that player's current (starting) tech level to the plot sets that player owns, the whole
//   Fire chain (Story_Event_Trigger, reward through apply_reward as at T9, dependants) applied at once, logged
//   "F 0 ... via=load". So the start-of-game tech spawns exist before tick 1 (in the initial CRC record and in the
//   galactic AI's first T7), and the T9 TECH_LEVEL poll cannot fire them again (fired, not Perpetual).
//   a2j t05 (legacy docs/re/A2J_T05_STORY_LOAD.md): before that tech pass, STORY_CONSTRUCT (+ STORY_CONSTRUCT_LEVEL for a starbase /
//   ground structure) for every starting-force object (retail L8: the creation path 0x400b40 raises them while the plots
//   are already loaded), in object creation order, to every plot set, logged "via=load:construct"; the planet levels are
//   the ones the object's creation left (a planet's k-th ground structure: level k). Inside the load pass, every object a
//   SPAWN_HERO / UNIQUE_UNIT reward creates raises CONSTRUCT the same way inside the reward call (before the firing
//   event's dependants), and after each load step the galactic events the load rewards raised are drained and routed at
//   once (trigger lines "T 0 ...", as the further rounds of a T9), not at T9 of tick 1. None of these load-time
//   CONSTRUCT dispatches writes a trigger line.
//
// T9 story service (SimHost::tick_once, after T7 players / T8 global Lua; legacy docs/re/STORY.md 4.1):
//   0. [port] the original dispatches game notifications synchronously when they happen; here the
//      galactic stream raised during the tick (and host events) is translated and dispatched at the
//      start of T9 (StoryModel::dispatch: active plots, armed + unfired + enabled events, per-type
//      match rules), then the player-scoped polls stand in for missing sources (STORY_TECH_LEVEL with
//      the plot set's tech level every T9, STORY_ACCUMULATE when its credits changed);
//   1. STORY_ELAPSED (story time = galactic mode seconds, paused = galactic pause counter);
//   2. per plot in the original's table order: the plot script's Lua service when its ServiceRate
//      (default 0.2 s) has elapsed since LastService (runs for suspended plots too), then for active
//      plots inactivity timers, the STORY_FLAG poll and Timeout expiry;
//   3. OBJECTIVE_TIMEOUT. (UNIT_PROXIMITY, CHECK_DESTROYED, FOG reveals, GENERIC battle_end_closed:
//      no source yet.)
//   Rewards the host applies (SET_TECH_LEVEL, CREDITS) run synchronously inside Fire (on_reward); the
//   galactic events they raise are dispatched in further rounds of the same T9 (at most kMaxRounds).
//   Story_Event_Trigger(name) reaches the plot's script synchronously at Fire (StoryModel::set_script_vm).
//   Story flags are one table for the session (legacy docs/re/STORY.md §0 [H]): every galactic plot set and the tactical plot set share
//   the first set's table (StoryModel::share_flags), so a mission's SET_FLAG ..._WIN reaches the campaign's STORY_FLAG.
//
// Notification mapping (legacy docs/re/STORY.md 5; planets are named by their TYPE name):
//   PlanetOwnerChanged   STORY_CONQUER (name = planet type, owner = new owner) + STORY_CONQUER_COUNT
//   ProductionCompleted  STORY_CONSTRUCT (name = built type, owner = producer [M]) + STORY_CONSTRUCT_LEVEL
//                        for a starbase (category 0, planet starbase level) or ground structure (1, ground
//                        base level)
//   FleetArrived         STORY_ENTER + STORY_MOVE, stopping arrivals only [port] (units = fleet contents)
//   FleetBounced         STORY_FLEET_BOUNCED
//   UnitsLanded          STORY_LAND_ON + STORY_DEPLOY (L1/S4 wave 1; units = the landed units: the last
//                        `value` surface units of the player [port])
//   ObjectDestroyed      STORY_DESTROY (name = type); a named hero (Is_Named_Hero, or a Company_Units member
//                        that is one) also STORY_DEFEAT_HERO once per hero type name (wave 1)
//   CorruptionChanged    STORY_CORRUPTION_CHANGED
//   PlanetDestroyed      [port poll, wave 1] a planet's destroyed flag went up: STORY_PLANET_DESTROYED
//   (poll)               STORY_BEGIN_ERA with STORY_TECH_LEVEL (same evaluator, BeginEra class)
// Fleet / landing unit lists given to the evaluators also hold the Company_Units member types of each unit
// [inferred: the original's fleet tests are recursive through fleets / transports; galactic teams carry
// no member objects] (the T log lines keep the unit types only).
// UI notifications (wave 1, notify_ui; the P2 HUD and later the galactic action dialogs call them):
// SELECT_UNIT, SELECT_PLANET, ZOOM_INTO/OUT_PLANET, CLICK_GUI, SPEECH_DONE, MOVIE_DONE, GENERIC,
// MISSION_LOST, BUY_BLACK_MARKET, GALACTIC_SABOTAGE, OPEN_CORRUPTION; queued and routed at the next T9
// after the galactic stream and the host events, one "T ... Ui<Kind>" line each.
//   BattleWon / BattleLost / BattleRetreat (S10)  STORY_WIN_BATTLES / STORY_LOSE_BATTLES / STORY_RETREAT,
//                        player-scoped to the winner / loser / retreating player; WIN/LOSE_BATTLES carry the location
//                        (the event's value, 1 land / 2 space) and the orbit record's Ship_Class lists
//                        (record_battle_composition) with the local player, for the Param3 test of space battles
//   BattleLost (land)    (wave 2a) also STORY_INVASION_BOUNCED to the loser's plot sets when the loser was the
//                        invader (the snapshot's attacker; without one: not the planet's owner at the previous
//                        service) [inferred], Enter family: planet, owner = loser, units = the invader's types
//
// L1/S4 wave 2a - BATTLES AND THE TACTICAL STORY (the original keeps one story manager per game mode, legacy docs/re/STORY.md 0):
//   begin_battle (battle host, at the tactical push): snapshot of the battle (planet, kind, attacker / defender,
//     per-player type names) for the later INVASION_BOUNCED
//     routing; STORY_SPACE_TACTICAL / STORY_LAND_TACTICAL dispatched at once to every player's galactic
//     plot set (legacy docs/re/STORY.md 4.1: these types are never queued; Param2 planet, StartTactical [inferred]); then the
//     tactical plot set is loaded (one StoryModel + one LuaVm per scripted plot, on the battle's store and
//     ObjectBridge) from every file named, in the original's order (land 0x3b81b0, space 0x4d7820 [H]): Param1 of each
//     STORY_*_TACTICAL event that fired, for that plot's player, then the battle's own mission for the local
//     player: the explicit file, or the Param7 plots of a LINK_TACTICAL reward recorded for that planet and kind
//     (linked_tactical()). A plot file named again replaces the earlier plot.
//   service() also runs the tactical T9 while a battle is attached, after the galactic one: queued
//     notify_tactical() notifications (routed to the tactical plot set: "the running mode's story manager"),
//     STORY_ELAPSED, per plot Lua + timers + FLAG, UNIT_PROXIMITY poll (local-player objects and plots), CHECK_DESTROYED
//     poll, OBJECTIVE_TIMEOUT (legacy docs/re/STORY.md 4.1 steps 2-5). Tactical story time = (float)(frame - begin frame) x
//     (float)seconds_per_frame, StoryModel::t9_seconds [port].
//   end_battle (battle host, before the pop): STORY_VICTORY (Param1 = winner faction names) to the tactical
//     plot set, then the tactical VMs and plot set are released.
// Not raised yet: FOG_*_REVEAL (fog of war); LOAD_TACTICAL_MAP and the notify_tactical kinds the battle host does
// not feed. Wave 2b (legacy docs/re/SCRIPT_GAPS.md §4): DIFFICULTY_LEVEL is never dispatched (as in 1.121);
// CORRUPTION_TACTICAL_COMPLETE / FAILED at end_battle of a pending corruption mission (set_corruption_mission);
// FILTER_* compare factions (StoryModel::faction_of); the original vf3 rules of the wave-2a [inferred] types. SPEECH_DONE's 60 s
// Timeout expires without firing (legacy docs/re/STORY.md §8 item 4) when no speech end is reported (the game host reports AudioSystem speech ends). Galactic notifications raised while a
// tactical mode runs are routed at once (the galactic sim emits nothing then).
//
// Lua bridge families attached to every story VM of the session (L1 stage 3):
//   * LuaPlayerWorld (players.hpp): backed by the
//     session's GalacticSim (credits, tech, factions; Find_Player, PlayerWrapper, Suspend_AI, ...);
//   * ObjectBridge (object_bridge.hpp): orders go through the host's CommandPipeline::execute_direct
//     (set_command_pipeline; the galactic mode routes them to GalacticSim::handle_command), the
//     enemy test is the player world's relation table, script-only object state lives here;
//     Change_Owner = GalacticSim::change_owner; containment (Get_Parent_Object, Get_Planet_Location,
//     Contains_Hero, ...) = GalacticSim::container_of / contents_of; Despawn / Destroy_Contained_Objects
//     = GalacticSim::destroy_object (wave 1); Reinforce_Unit / Spawn_From_Reinforcement_Pool use the
//     bridge's direct-spawn stand-ins (no tactical reinforcement system yet);
//   * one PresentationLog (presentation.hpp) for the whole session: camera / fade / audio / UI and
//     object effect calls of every story script, for R1 / P1 / P3 to drain (presentation()).
// LuaHost::campaign is true for story VMs (Is_Campaign_Game).
//
// Determinism: single-threaded (sim thread), vectors in load / stream order, names compared ASCII
// case-insensitively; the per-tick CRC system "story" (SimConfig::story_crc) hashes every model
// (StoryModel::hash), the per-event construct counters, the trigger count, the player world
// (LuaPlayerWorld::hash) and the object bridge's script state (ObjectBridge::hash). Lua VM state and
// the presentation log are not hashed.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/commands/port_subtypes.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/core/sim_rng.hpp"  // mcx6 RANDOM_STORY stream
#include "alamo/galactic/galactic_events.hpp"
#include "alamo/galactic/galactic_parts.hpp"  // StoryGates (STY1)

namespace alamo {
class FileProvider;
class GameRandom;
class StateHasher;
class ByteWriter;
class ByteReader;
}  // namespace alamo
namespace alamo::data {
struct CampaignDef;
}
namespace alamo::galactic {
class GalacticSim;
struct BattleRequest;
}  // namespace alamo::galactic
namespace alamo::objects {
class GameObjectTypes;
class ObjectStore;
struct ObjectHandle;
}  // namespace alamo::objects
namespace alamo::lua {
class StoryModel;
class StoryTable;  // storyb t10
class StoryHolocron;
class LuaVm;
class LuaPlayerWorld;
class GlobalValueStore;  // Int-final
class ObjectBridge;
class PresentationLog;
struct StoryEvent;
struct StoryNotification;
}  // namespace alamo::lua
namespace alamo::commands {
class CommandPipeline;
}

namespace alamo::sim {

// One plot set: the plots file loaded for one player.
struct StoryPlotSet {
    int32_t player = -1;
    std::string plots_file;  // e.g. "Story_Plots_Campaign_Underworld.XML"
};

// The campaign's plot sets in the original's load order (legacy docs/re/STORY.md §2.1 [H]): Rebel_Story_Name, Empire_Story_Name,
// Underworld_Story_Name (each when that faction has a player), then every <Story_Name> "Faction, plot file, ..." pair in
// list order (mods: Thrawn's Revenge; [port] a pair whose faction has no player is skipped).
std::vector<StoryPlotSet> campaign_plot_sets(const data::CampaignDef& campaign, const galactic::GalacticSim& sim);

struct StoryStart {
    const FileProvider* files = nullptr;  // Data\XML plots + Data\Scripts (outlives the session)
    std::vector<StoryPlotSet> plot_sets;  // load order
    bool lua = true;                      // run the plots' Lua scripts
    // Int-final: the session-wide GlobalValue table attached to every plot VM (SimHost::start_story fills it with
    // SimHost::global_values() when null). Null: the process table (L1 bindings fallback).
    lua::GlobalValueStore* global_values = nullptr;
    // #1929 (09g): per-session fallback GlobalValue store used when neither a table nor an AI host is attached
    // (SimHost::start_story fills it with SimHost::fallback_values() when null).
    lua::GlobalValueStore* fallback_values = nullptr;
};

// Host events (not from the galactic stream).
enum class StoryHostEvent : uint8_t { TacticalStarted = 0, TacticalEnded = 1 };

// the PortExtension subtype of the local player's story Esc (no payload; StorySession::handle_esc). Defined
// here so every host applies the same command: alamo_game (game story_ui.hpp story_esc_event) and alamo_headless's
// --story-esc-at.
inline constexpr uint16_t kStoryEscSubtype = commands::port_subtype::kStoryEsc;  // "SE"

// UI / player-action notifications (StorySession::notify_ui). Story type and evaluator (legacy docs/re/STORY.md 0.1, 5):
//   SelectUnit       STORY_SELECT_UNIT (SingleObjectName: name = the object's type, filter on its owner)
//   SelectPlanet     STORY_SELECT_PLANET   } SelectPlanet class: Param1 planet names, compared with the
//   ZoomIntoPlanet   STORY_ZOOM_INTO_PLANET} planet's type name (generic parameter rule)
//   ZoomOutPlanet    STORY_ZOOM_OUT_PLANET }
//   ClickGui         STORY_CLICK_GUI        (String class: Param1 empty or names `name`; same below)
//   SpeechDone       STORY_SPEECH_DONE      (name = the speech / dialog event name)
//   MovieDone        STORY_MOVIE_DONE       (MovieDone class; generic rule, Param1 = movie name)
//   Generic          STORY_GENERIC
//   MissionLost      STORY_MISSION_LOST
//   BuyBlackMarket   STORY_BUY_BLACK_MARKET (name = item Name), raised by the host's black-market buy handler at click
//                      time (L1P4_LUA_GAPS 2); every plot set, not only the buyer's.
//   GalacticSabotage   ignored by notify_ui: STORY_GALACTIC_SABOTAGE (name = structure type) is routed from the
//                      galactic stream's GalacticSabotage events to every plot set (L1P4_LUA_GAPS 2.5). Story rewards
//                      GIVE_BLACK_MARKET (bm_give_item, plot player) and SABOTAGE_STRUCTURE (sabotage_structure_reward;
//                      Param1 = planet type name, case-insensitive) are applied by the host.
//   OpenCorruption   STORY_OPEN_CORRUPTION  (name = the planet's type name, or the object's)
enum class StoryUiEvent : uint8_t {
    SelectUnit = 0, SelectPlanet, ZoomIntoPlanet, ZoomOutPlanet, ClickGui, SpeechDone, MovieDone, Generic,
    MissionLost, BuyBlackMarket, GalacticSabotage, OpenCorruption, Count
};
std::string_view story_ui_event_name(StoryUiEvent e);  // "SelectUnit", ...
std::string_view story_ui_event_type(StoryUiEvent e);  // "STORY_SELECT_UNIT", ...

struct StoryUiNotification {
    StoryUiEvent kind = StoryUiEvent::Count;
    int32_t player = -1;      // the acting (local) player (event filters; the tactical set); every galactic set hears it
    int32_t object = 0;       // ObjectId in the galactic store (selected unit, planet, sabotaged object); 0 = none
    std::string name;         // explicit name (GUI element, speech, movie, tech, type / planet name)
    // L1/S4 wave 1 (tactical): raised on the battle screen. SelectUnit (object = an ObjectId in the BATTLE's store),
    // ClickGui (tactical HUD component) and SpeechDone go to the attached tactical plot set as TacticalStoryEvent
    // SelectUnit / ClickGui / SpeechDone (notify_tactical) of the battle's local player, or -1, for every plot (0x32e5f0 [H]).
    // SelectUnit / ClickGui never reach the galactic plot sets (dropped without a tactical plot set); SpeechDone and the
    // other kinds also go the galactic way [inferred: a galactic plot's speech can end after the tactical push].
    bool tactical = false;
};

// ---- L1/S4 wave 2a: battles and the tactical story ----

// A file of tactical plots (Story_Plots_*.xml) and the player its plots belong to.
struct TacticalPlots {
    int32_t player = -1;
    std::string file;
    friend bool operator==(const TacticalPlots&, const TacticalPlots&) = default;
};

// What the battle host passes at the tactical push (begin_battle).
struct StoryBattleStart {
    const galactic::BattleRequest* request = nullptr;  // the conflict (planet, kind, players, forces, starbase / structures)
    objects::ObjectStore* store = nullptr;  // the tactical mode's primary store (the tactical scripts' objects)
    // The battle's object bridge (orders pipeline, change_owner + TreeSet, abilities, anim, ...); nullptr = a
    // session-owned store-only bridge. Must outlive the battle (end_battle).
    lua::ObjectBridge* bridge = nullptr;
    int32_t local_player = -1;     // the machine's local player; -1 = see begin_battle
    std::string plots_file;        // the battle's own mission plots (Story_Plots_*.xml); "" = from the story (see above)
    double seconds_per_frame = 1.0 / 30.0;
    // CHECK_DESTROYED DESTROY_ALL / DESTROY_ALL_UNITS override [port]: true when `player` has nothing left. Unset (the
    // battle host leaves it unset): the original's store rule (wave 2b, legacy docs/re/SCRIPT_GAPS.md §4.8) - no live SELECTABLE
    // object of the player (units only: DUMMY_LAND_BASE_LEVEL_COMPONENT objects ignored). The original counts the
    // mode's objects only, so units still in a reinforcement pool do not keep a side alive.
    std::function<bool(int32_t player, bool units_only)> side_destroyed;
    // Wave 2b (legacy docs/re/SCRIPT_GAPS.md §4.1): STORY_SPACE/LAND_TACTICAL are dispatched in single-player games only.
    bool multiplayer = false;
    // #1239: the map's secondary structure type (TacticalBattle::map_secondary_type; UINT32_MAX = none): picks the land
    // sandbox plot and fills its objective 2.
    uint32_t map_secondary_type = UINT32_MAX;
    // Wave 2b HOOK [fog agent] (legacy docs/re/FOG_OF_WAR.md §6.6): polled each tactical T9 when set (unset: the two types never
    // fire). fog_point_visible = !FOW_Point_Test(player, pos, force 0) fogged (STORY_FOG_POSITION_REVEAL, Param1
    // "x y z"); fog_object_visible = !FOW_Object_Hidden(player, object, 0) (STORY_FOG_OBJECT_REVEAL, Param1 = a type
    // name; [port] fires at most once per poll, the original once per matching object).
    std::function<bool(int32_t player, double x, double y, double z)> fog_point_visible;
    std::function<bool(int32_t player, int32_t object)> fog_object_visible;
};

// Tactical notifications the battle host feeds (notify_tactical). Story type (SingleObjectName family unless
// noted; name = the subject's type name unless `name` is given; filter owner = the subject's owner):
//   Destroyed          STORY_TACTICAL_DESTROY (Destroy: Param1 type names, empty = any; Param3 count) + a named
//                      hero (or a team carrying one) STORY_DEFEAT_HERO
//   HardpointDestroyed STORY_ATTACK_HARDPOINT (name = the hardpoint's name; filter owner = the attacker's: `other`
//                      object or `player`)  [S9 CombatSystem::hardpoint_events / AbilitySystem hardpoint_offline]
//   Reinforced         STORY_REINFORCE        UnitArrived  STORY_UNIT_ARRIVED     FullStop  STORY_FULL_STOP
//   Garrisoned         STORY_GARRISON_UNIT    HeroCaptured STORY_CAPTURE_HERO
//   StructureCaptured  STORY_CAPTURE_STRUCTURE (generic rule, Param1 = type name)
//   UnitCommanded      STORY_COMMAND_UNIT (name = unit type, target = `other`'s type, distance)
//   UnitGuarding       STORY_GUARD_UNIT (name = guarding unit type, target = guarded `other`'s type)
//   BaseDestroyed      STORY_DESTROY_BASE (generic rule, Param1 = type name)
//   LoadTacticalMap    STORY_LOAD_TACTICAL_MAP (generic rule, Param1 = name)
//   SelectUnit         STORY_SELECT_UNIT (L1/S4 wave 1 tactical UI, from notify_ui with `tactical`; filter = its owner)
//   ClickGui           STORY_CLICK_GUI  } String class: name = the HUD component / speech event; filter owner = the
//   SpeechDone         STORY_SPEECH_DONE} acting player
enum class TacticalStoryEvent : uint8_t {
    Destroyed = 0, HardpointDestroyed, Reinforced, UnitArrived, FullStop, Garrisoned, HeroCaptured, StructureCaptured,
    UnitCommanded, UnitGuarding, BaseDestroyed, LoadTacticalMap, SelectUnit, ClickGui, SpeechDone, Generic, Count
};
std::string_view tactical_story_event_name(TacticalStoryEvent e);  // "Destroyed", ...
std::string_view tactical_story_event_type(TacticalStoryEvent e);  // "STORY_TACTICAL_DESTROY", ...

struct TacticalStoryNotification {
    TacticalStoryEvent kind = TacticalStoryEvent::Count;
    int32_t object = 0;     // subject ObjectId in the battle's store (resolved at the call; 0 = none)
    int32_t other = 0;      // killer / attacker / target / guarded object (0 = none)
    int32_t player = -1;    // filter owner when the object is gone (-1 = the subject's owner)
    std::string name;       // explicit name (hardpoint name; type name of a removed subject)
    double distance = -1.0; // UnitCommanded: destination distance to the target (< 0 unknown)
    // Wave 2b: UnitCommanded = the order's destination (COMMAND_UNIT data2, legacy docs/re/SCRIPT_GAPS.md §4.3). Without it the
    // `other` object's position stands in [port].
    bool has_position = false;
    double x = 0.0, y = 0.0, z = 0.0;
};

// A LINK_TACTICAL reward fired by a galactic plot (Reward_Param1..: planet, SPACE / LAND / GROUND, attacker
// faction, map, defender faction, units, plots file, ...). Recorded for the battle host (a story-forced battle)
// and for begin_battle's plots lookup (consumed there).
struct StoryLinkedTactical {
    uint64_t frame = 0;
    int32_t plot_set = -1;
    std::vector<std::string> params;  // Reward_Param1..N as text
    bool used = false;                // its plots were loaded by a begin_battle
};

// A game-side trigger in story terms (one line of the trigger log).
struct StoryTrigger {
    uint64_t frame = 0;  // global frame of the service that routed it
    uint32_t index = 0;  // index in the session's trigger stream
    std::string kind;    // galactic_event_name() or "TacticalStarted" / "TacticalEnded"
    galactic::GalacticEvent event;  // raw payload (galactic kinds)
    std::string planet, other_planet;  // planet names ("" = none)
    std::string type;                  // object type name ("" = none)
    std::string faction, other_faction;  // faction names of player / other_player ("" = none)
    std::vector<std::string> units;      // fleet events: unit type names of the fleet (content order)
    std::string text() const;            // canonical one-line form (log)
};

// One fired story event with its cause (one line of the fired log).
struct StoryLogEntry {
    uint64_t frame = 0;
    uint32_t sequence = 0;   // per plot set fired-log sequence
    uint32_t plot_set = 0;
    std::string plot, event, type, params, reward;
    std::string via;  // "clock" (update / settle), "trigger:<kind>#<index>", "lua", "load"
    std::string text() const;
};

// q6: one SWITCH_CONTROL story reward (legacy docs/re/AI_GALACTIC.md §1.2: reward case 0x30 -> Player::Set_AI_Type, then the
// difficulty). Reward_Param1 = the player (a faction name, also when set from Lua, e.g. Thrawn's Revenge's
// StoryUtil.ChangeAIPlayer: Set_Reward_Parameter + Story_Event; "#player:N" only from a save made before q6 t03, when a
// player object was accepted), Reward_Param2 = the AIPlayerType name ("Human"
// removes the AI). `player` is the resolved player index (-1 = no such faction / player).
struct StorySwitchControl {
    uint64_t frame = 0;
    uint32_t plot_set = 0;
    int32_t player = -1;
    std::string player_text;  // Reward_Param1 as text
    std::string ai_type;      // Reward_Param2, trimmed
};

// STY1 lane B (legacy docs/re/STORY_REWARDS_GALACTIC.md §2): the tutorial rewards' state. GUI event kinds of ENABLE_EVENT /
// DISABLE_EVENT (Reward_Param1): TUTORIAL_CLICK_GUI 1, TUTORIAL_CLICK_PLANET 2, TUTORIAL_DRAG_FLEET 3, TUTORIAL_ZOOM 4,
// TUTORIAL_ALL 5. The gate (0x446220) has two modes: mode "all allowed" blocks the listed records; mode "only listed" allows
// the listed records. The GUI handlers ask gui_event_allowed() before they raise a tutorial notification.
struct StoryGuiRecord {
    int32_t kind = 0;
    std::string name1, name2;
    friend bool operator==(const StoryGuiRecord&, const StoryGuiRecord&) = default;
};
struct StoryTutorialState {
    bool all_allowed = true;                // gate mode 1 (default)
    std::vector<StoryGuiRecord> allowed;    // used in mode 0
    std::vector<StoryGuiRecord> blocked;    // used in mode 1
    std::vector<int32_t> marked_players;    // TUTORIAL_PLAYER: players whose "tutorial" byte is set (player +0x3c0), mark order
    std::vector<std::string> finished;      // FINISHED_TUTORIAL names (upper-case text as written), first-seen order; the host
                                            // persists them with the profile (retail: options key TutorialsPlayed)
    bool skirmish_rules = false;            // SKIRMISH_RULES 1, until a battle ends (battle colours, #2189; retail's credit cap [L])
    uint32_t filter_resets = 0;             // RESET_GALACTIC_FILTERS count (the galaxy GUI resets its four filters)
    uint32_t sandbox_requests = 0;          // SET_SANDBOX_OBJECTIVES count (retail body not decoded [L])
    bool is_default() const {
        return all_allowed && allowed.empty() && blocked.empty() && marked_players.empty() && finished.empty() &&
               !skirmish_rules && filter_resets == 0 && sandbox_requests == 0;
    }
};

// LOAD_CAMPAIGN (§2.1): retail stores a pending campaign record; the story controller's per-frame update ends the running
// game and starts it. The port queues the request here; the game host takes it (StorySession::take_load_campaign)
// on the next frame and starts that campaign.
struct StoryLoadCampaign {
    uint64_t frame = 0;
    std::string name;       // Reward_Param1, as written (selects the campaign set)
    int32_t side = 0;       // Reward_Param2: a faction index (faction list order); the set member it starts as active player
    std::string upper_name; // the name upper-cased (the campaign table key)
    int32_t difficulty = -1;  // Reward_Param3 when 0..2 (the new game's difficulty), else -1 (difficulty 1)
    int32_t tech = -1;        // Reward_Param4 when 0..5 (every player's tech level), else -1 (the campaign's own)
};

// #51 t03: the Play_Lightning_Effect block length (lua::lightning_block_frames) of each LightningEffect record in
// Data\XML\LightningEffectTypes.xml (Number_Bolts, Bolt_Creation_Interval_Min / _Max, Fadeout_Time_Max, Replace_Faded;
// the render library's defaults for a missing tag), by upper-cased name; empty without the file. StorySession::start sets
// it as the presentation log's lightning_frames_of, so alamo_game and alamo_headless block for the same length.
std::map<std::string, uint32_t> lightning_block_table(const FileProvider& files);

class StorySession {
public:
    // mcx5 (MCX5_RE_ANSWERS Q4.3 [H]): retail fires a reward's dependants and the notifications it raises synchronously,
    // with no round cap (only RESET_BRANCH nests at most 3); was 8 here. A cascade that never settles waits a service.
    // limit: guard T9 drain rounds per service (retail: no cap; a runaway cascade is deferred, not dropped)
    static constexpr int kMaxRounds = 1024;

    // `store` = the galactic mode's primary store (scripts' object handles); all references must outlive
    // the session.
    StorySession(galactic::GalacticSim& sim, objects::ObjectStore& store, const objects::GameObjectTypes& types,
                 GameRandom& rng);
    ~StorySession();
    StorySession(const StorySession&) = delete;
    StorySession& operator=(const StorySession&) = delete;

    // Loads the plot sets and starts their scripts (see the header comment). A set that cannot load is a diagnostic
    // and drops that set only (plot_set_count() is then below the listed sets); false when none of the listed sets loads.
    // Lua errors are diagnostics only.
    bool start(const StoryStart& s, std::vector<std::string>* diagnostics = nullptr);

    // T9. `frame` = global frame, `mode_seconds` = galactic mode time.
    // galactic_top: the galactic mode is the top mode. #51 t05: retail's T9 runs only the current mode's story manager
    // (0x3271d0 on the current mode), so the galactic plots' Lua is not serviced while a battle is on top.
    void service(uint64_t frame, double mode_seconds, bool galactic_top = true);
    // The T9 time argument (legacy docs/re/STORY.md 4.7 / 7.3 [H]) = (float)(mode frame) x seconds-per-frame (1/30 as a float),
    // computed in float and widened (StoryModel::t9_seconds). A pure function of the mode frame: never wall time, so
    // identical for every worker count and compiler. SimHost::tick_once passes it to service(); the tactical T9
    // uses it with (frame - begin frame).
    static double t9_seconds(uint64_t mode_frame);
    // Host events (tactical mode pushed / popped over the galaxy); routed at the next service.
    void host_event(StoryHostEvent e, uint64_t frame);
    // UI / player-action notification (P2 HUD, galactic dialogs, P3 speech / movie end). Call on the sim
    // thread between ticks; queued in call order and routed at the next service (after the galactic
    // stream and host events) [port: the original dispatches synchronously, legacy docs/re/STORY.md 4.1]. Single-player:
    // a local UI action is not part of the lockstep command stream (multiplayer would have to send it as
    // a command; story events are Multiplayer-gated anyway, legacy docs/re/STORY.md 4.3). Not hashed while queued.
    void notify_ui(const StoryUiNotification& n);
    // Where script orders go (CommandPipeline::execute_direct at the VM frame); nullptr = not issued.
    // The host sets it before every service (its pipeline is rebuilt by replay_from / new sessions).
    void set_command_pipeline(commands::CommandPipeline* pipeline);
    // fan-out for the scheduled Lua collections of the plot VMs at the start of every service
    // (lua/gc_schedule.hpp); any value gives identical results. Default serial.
    void set_lua_gc_parallel_for(ParallelFor pf) { lua_gc_pf_ = std::move(pf); }

    // ---- L1/S4 wave 2a: battles and the tactical story (header comment) ----
    // At the tactical push (after the battle's store and bridge exist, before its first tick): battle snapshot,
    // STORY_SPACE/LAND_TACTICAL to every galactic plot set (synchronous), tactical plot set + VMs.
    // A battle still attached is ended first (end_battle(-1)). Returns true when a tactical plot set was
    // loaded (false: no plots for this battle, or a plots file that cannot be read - see `diagnostics`).
    // The battle's local player: s.local_player, else the galaxy's, else the player of the last plots file, else the
    // first participant with a galactic plot set, else the attacker.
    bool begin_battle(const StoryBattleStart& s, uint64_t frame, std::vector<std::string>* diagnostics = nullptr);
    // Before the tactical pop: STORY_VICTORY (n.name = the winner's faction) to the tactical plot set, then the
    // tactical VMs / plot set are released (their log lines stay). No-op without an attached battle.
    void end_battle(int32_t winner, uint64_t frame);
    bool battle_attached() const;
    // bkc1 t01 (legacy docs/re/BKC1_RE_ANSWERS.md Q1 [H]): the Esc key during a story cinematic. esc_goes_to_story(): the
    // cinematic camera is on (Lua Start_Cinematic_Camera: the controller's state 4) and no Lua Bink movie plays (an Esc
    // then only stops the movie); the host sends the key here instead of opening the pause menu. handle_esc(): for every
    // active plot of the current mode's story manager (the attached battle's tactical plot set when a battle runs, which
    // may have none; else the galactic sets in set order), in plot-table order, calls the plot script's global
    // Story_Handle_Esc() when it is a Lua function: no arguments, results ignored, a missing function is no error.
    // Returns the number of calls made. Retail calls it from the message pump between ticks; the port applies it as a
    // port command (game story_ui.hpp kStoryEscSubtype) before the next tick's systems, so threads it creates first
    // run at that tick's T9, as in retail.
    bool esc_goes_to_story() const;
    uint32_t handle_esc();
    // #1869 (the directed story sweep, alamo_headless --sweep story): fires event `event` of plot `plot` of plot set `set`
    // as the host fire does (lua::StoryModel::trigger_event: whatever its armed / fired state; not when disabled or
    // waiting out an Inactive_Delay), with its Story_Event_Trigger, reward and dependants, then logs what fired (via=sweep)
    // and the fire's Lua errors at once. The game never calls it. False when the event did not fire.
    bool sweep_fire(size_t set, uint32_t plot, uint32_t event);
    // Tactical notification (battle host, sim thread): names / owners resolved now from the battle's store,
    // queued and routed at the next service. Ignored without an attached battle.
    void notify_tactical(const TacticalStoryNotification& n);
    // L1 systems (TSW_PLANET_DESTROY §7): a tactical super weapon destroyed galactic planet (destroyer = its owner)
    // during the attached battle. STORY_PLANET_DESTROYED goes to the tactical plot set at once (the current mode's story
    // manager); the galactic plots never hear it (the poll marks it seen; its stream event carries value 1 and is skipped).
    void planet_destroyed_in_battle(PlanetIndex planet, int32_t destroyer, uint64_t frame);
    // The tactical plot set while a battle is attached (nullptr otherwise).
    const lua::StoryModel* tactical_model() const;
    lua::StoryModel* tactical_model();
    const std::vector<StoryLinkedTactical>& linked_tactical() const { return linked_; }
    // S4: the battle's local player (COMMAND_UNIT / GUARD_UNIT, legacy docs/re/SCRIPT_GAPS.md §4.3 / §4.4; UNIT_PROXIMITY, fog
    // polls); -1 without a tactical plot set.
    int32_t tactical_player() const;
    // The files whose plots the battle runs, in load order, without the sandbox plot (none without a tactical plot set).
    std::span<const TacticalPlots> tactical_plots() const;
    // L1/S4 wave 1 (game host): the last of them ("" without one) - the STORY_MISSION_LOST name the game host raises when
    // the local player loses that battle (0x32f3e0: the story manager's name, which each 0x329aa0 load sets [H]).
    std::string tactical_plots_file() const;
    // Wave 2b (legacy docs/re/SCRIPT_GAPS.md §4.7): a pending corruption mission (the original's GMM +0x1f4 corrupting player /
    // +0x1f8 corruption type), set by whoever starts the mission's battle (no source in the port yet). At the next
    // end_battle: the winner is that player -> the corruption is applied to the battle planet
    // (GalacticSim::set_corruption) and STORY_CORRUPTION_TACTICAL_COMPLETE goes to the galactic plot sets, else
    // STORY_CORRUPTION_TACTICAL_FAILED; then the mission is cleared. player < 0 clears it.
    void set_corruption_mission(int32_t player, int32_t corruption_type);
    // --- S4 (legacy docs/re/L1_S4_REMAINING.md §4.4): the battle-load screen (battle host, before the map is fixed): STORY_LOAD_TACTICAL_MAP
    // (planet, kind 0 land / 1 space) dispatched at once to the galactic plot sets; a SET_TACTICAL_MAP reward fills the
    // land / space map slot, which take_tactical_map() returns and clears (the battle start reads and clears it).
    void load_tactical_map(PlanetIndex planet, bool space, uint64_t frame);
    std::string take_tactical_map(bool space);
    // --- end S4 ---
    // --- fog follow-up: story reward ENABLE_FOW (legacy docs/re/FOG_OF_WAR.md §6.6, reward 0x1c) from any plot set: fn(Reward_Param1
    // given, atoi(Reward_Param1)). The battle host sets it (CampaignBattles: the running battle's
    // FogOfWar::reward_enable_fow, else its carried FOW-active / render option). Unset: the reward does nothing [port].
    void set_enable_fow_hook(std::function<void(bool has_param, int32_t value)> fn) { enable_fow_ = std::move(fn); }
    // --- end fog follow-up ---
    // #1347: the running land battle's current weather Objective_Text (0x468940 on the weather state; "" none), the
    // sandbox objective list's first line. The battle host sets it (CampaignBattles). Unset: no line [port].
    void set_weather_objective_hook(std::function<std::string()> fn) { weather_objective_ = std::move(fn); }
    // The game text table for Lua Add_Dialog_Text (StoryModel::text_lookup) of every plot set, now and later. Unset
    // (headless): text ids show as themselves.
    void set_text_lookup(std::function<bool(std::string_view id, std::string& out)> fn);
    // q6: story reward SWITCH_CONTROL from any plot set goes to the host's AI (StorySwitchControl), synchronously while
    // the reward applies (T9, or a load-time Lua Story_Event). The host owns the AI players: it sets the type and
    // difficulty and gives a player that has no AI controller one. Unset: the reward does nothing [port]. SimHost installs
    // its hook (SimHost::set_switch_control_hook) before the plots load. Not hashed (the AI world hashes its own state).
    void set_switch_control_hook(std::function<void(const StorySwitchControl&)> fn) { switch_control_ = std::move(fn); }
    // --- story t06 wiring (the tactical victory monitor, BT §3.1a): rewards of the TACTICAL plot set go to the running
    // battle. ENABLE_VICTORY -> enable(Reward_Param1 given, atoi(Reward_Param1)); VICTORY -> victory(Reward_Param1 = the
    // faction name as written, atoi(Reward_Param2) != 0 = short and silent); the battle host resolves the faction (unknown:
    // "Unable to find faction %s to force victory", nothing). Unset: nothing. A galactic plot set's rewards act
    // on the galactic monitor directly: GalacticSim::victory_hold_raise / victory_hold_release / story_victory (the
    // campaign end, galactic::check_victory); an unknown VICTORY faction is logged in lua_messages(). ---
    void set_victory_hooks(std::function<void(bool has_param, int32_t value)> enable,
                           std::function<void(const std::string& faction, bool short_silent)> victory) {
        enable_victory_ = std::move(enable);
        victory_ = std::move(victory);
    }
    // --- OI host (owner: game host agent): presentation tap of every batch T9 drains from the galactic event stream
    // (round 0 = the T2..T8 events; rounds 1+ = events raised inside T9 by Lua calls / story rewards, e.g. Lua
    // Activate_Ability's SpecialDialog for a human). Read-only: called before the batch is routed; it must not change
    // sim state. Not hashed. ---
    void set_drain_tap(std::function<void(int round, const std::vector<galactic::GalacticEvent>& events)> fn) {
        drain_tap_ = std::move(fn);
    }
    // --- end OI host ---
    // q6 t09 (SimHost only): every drained batch (all rounds, stream order), after the drain tap, for the GameScoring
    // event calls. Read-only: the host copies the events and calls the script after T9 (SimHost::tick_once).
    void set_scoring_tap(std::function<void(const std::vector<galactic::GalacticEvent>& events)> fn) {
        scoring_tap_ = std::move(fn);
    }
    // --- OI galactic (owner: galactic agent): BT §1.6 story lock 0x4472a0 ("this planet's battle must be fought"),
    // written by the story rewards DISABLE_AUTORESOLVE / ENABLE_AUTORESOLVE (global flag +0x41) and
    // RESTRICT_AUTORESOLVE (Param1 planet, Param2 1 add / 0 remove: the planet list +0x308) [M: field wiring]. Read by
    // CampaignBattles' conflict decision through SimHost::story() (a locked human-involved conflict is fought).
    // No source is specified for the story-sequence-active flag (0x140b154d0), so none is offered. Not hashed. ---
    bool autoresolve_locked(PlanetIndex planet) const;
    // mcx6 t03 (legacy docs/re/STORY.md §5 "Battle composition", mcx6 Q14): the story manager's orbit record 0x449f10. The battle
    // host calls it from the decide state of a space conflict the local player attacks or defends
    // (galactic::ConflictManager::on_space_decide), before the fight / auto-resolve choice. Both lists are cleared, then
    // every live fleet in orbit of `planet` (orbit order) adds the Ship_Class of each of its contents (-1 when the type
    // has none) to the local list when the fleet's owner is the local player, else to the other list. The lists stay
    // until the next record (AI-vs-AI conflicts record nothing, so they go stale), are saved (version 7) and are what
    // WIN/LOSE_BATTLES' Param3 test reads for fought and auto-resolved space battles alike. Not hashed: they are derived
    // from the hashed galactic state, and what they change (fired events) is hashed. [port] the port's orbit list holds
    // fleets only (no starbase object in orbit).
    void record_battle_composition(PlanetIndex planet);
    const std::vector<int32_t>& battle_composition(bool local) const { return local ? comp_local_ : comp_other_; }
    // the Raid_Force_* test (0x432e20, ConflictManager::raid_force) the Enter family's Param7 ("raid fleets
    // only") asks about the dispatched fleet's contents. The battle host installs it. Unset: no fleet is raid capable.
    void set_raid_test(std::function<bool(int32_t player, const std::vector<objects::ObjectHandle>& units)> fn) {
        raid_test_ = std::move(fn);
    }
    // --- STY1 lane B: story rewards that change campaign rules (legacy docs/re/STORY_REWARDS_GALACTIC.md) ---
    // The rules the galactic rewards switch (planet restrictions, invasion / sabotage / corruption locks, fleet combining,
    // bounty collection, victory movie, power table, reinforcement switches). The session owns, saves and hashes them and
    // hands every change to the sim (GalacticSim::set_story_gates).
    const galactic::StoryGates& gates() const { return gates_; }
    // True when the story did not disable `player`'s reinforcements (DISABLE_REINFORCEMENTS; default enabled).
    bool reinforcements_enabled(int32_t player) const;
    // true when the story did not disable `player`'s retreat (DISABLE_RETREAT, a faction-keyed list in retail; default enabled).
    bool retreat_enabled(int32_t player) const;
    const StoryTutorialState& tutorial() const { return tutorial_; }
    // The tutorial's GUI event gate (0x446220): the GUI handlers drop a tutorial event that is not allowed.
    bool gui_event_allowed(int32_t kind, std::string_view name1 = {}, std::string_view name2 = {}) const;
    // LOAD_CAMPAIGN: the queued request (one at a time, newest wins), cleared by taking it.
    const std::optional<StoryLoadCampaign>& pending_load_campaign() const { return load_campaign_; }
    std::optional<StoryLoadCampaign> take_load_campaign();
    // Tactical rewards of the tactical plot set the battle host applies to its battle: CHANGE_OWNER,
    // DESTROY_OBJECT, BOMBARD_DELAY, with Reward_Param1..N as text. Unset: the reward does nothing.
    void set_tactical_reward_hook(std::function<void(const std::string& type, const std::vector<std::string>& params)> fn) {
        tactical_reward_ = std::move(fn);
    }
    // mcx6 (legacy docs/re/STORY_REWARDS_GALACTIC.md §1.11 - §1.13, §1.20): FORCE_RETREAT, SET_HEALTH, SET_SPAWN and
    // DISABLE_SPECIAL_STRUCTURE act on the current mode: while a battle is attached they go to the same hook (any plot
    // set), after the session checked their required parameters.
    // mcx6 PICK_PLANET / RANDOM_STORY change plot definitions; the session keeps the changes in order (saved, hashed once
    // any exists) and replays them on load: definition_edits(). One made while a battle is attached changes the battle's
    // tactical plot set only (`tactical`); it is replayed when a load rebuilds that battle and dropped when the battle
    // ends. A load replaces the session's edits with the save's (the ones that differ are undone, then the save's
    // applied), after every other check of the save passed.
    struct DefinitionEdit {
        uint8_t kind = 0;      // 0 = a RANDOM_STORY plot (set, name a, xml b); 1 = a PICK_PLANET substitution (a -> b)
        uint32_t set = 0;      // plot set number (kind 0; the tactical set's for a tactical edit)
        std::string a, b;
        bool tactical = false;  // made while a battle was attached: the tactical plot set's (story save v8)
        friend bool operator==(const DefinitionEdit&, const DefinitionEdit&) = default;
    };
    const std::vector<DefinitionEdit>& definition_edits() const { return def_edits_; }
    uint32_t random_story_count() const { return random_story_count_; }
    // --- end STY1 lane B ---
    // --- end OI galactic ---

    // ---- attached Lua families ----
    lua::PresentationLog* presentation();
    const lua::PresentationLog* presentation() const;
    lua::ObjectBridge* object_bridge();
    lua::LuaPlayerWorld* player_world();
    // the galactic mode's plot table (every galactic plot set; null before the sets load) and the first set's
    // model (AI story flags are raised on every set's model, StoryModel::raise_ai_flag), for the galactic AI's plan VMs.
    lua::StoryTable* galactic_story_table();
    lua::StoryModel* first_story_model();

    // the Reward_Type names apply_reward has a handler for (exact, upper case), in registration order. The
    // coverage test checks them against story_reward_table()'s Session rows.
    static bool has_reward_handler(std::string_view name);
    static std::vector<std::string_view> reward_names();

    // ---- results ----
    const std::vector<StoryTrigger>& triggers() const { return triggers_; }
    const std::vector<StoryLogEntry>& log() const { return log_; }
    // Lua errors / messages (not part of the checksum or the golden log).
    const std::vector<std::string>& lua_messages() const { return lua_messages_; }
    size_t plot_set_count() const { return sets_.size(); }
    const lua::StoryModel& model(size_t set) const;
    lua::StoryModel& model(size_t set);
    int32_t plot_set_player(size_t set) const;
    // q6 t14 (GALACTIC_DIALOGS §2.8): the game's one holocron list, shared by every plot set (galactic and tactical);
    // nullptr without plot sets. Saved with the session (save version 3). mark_holocron_read: the summary dialog showed
    // record `index` (0x1089e0 read = 1; no sim rule reads the flag, so a UI call is safe for the CRC).
    const lua::StoryHolocron* holocron() const;
    void mark_holocron_read(size_t index);
    size_t script_count() const;
    // #954 (a probe): the times this session ran story Lua - a script's require, its Base_Definitions call, its main
    // thread made, a resume of its threads (at load or at a service) or a delivery of queued story events. A load runs
    // none: a battle rebuilt from a save makes its tactical scripts by name and fills them from the save.
    uint64_t script_runs() const { return script_runs_; }
    // Text form of the whole run: "# header", then every trigger ("T ...") and fired event ("F ...") in
    // the order they happened. Byte-identical across worker counts and compilers.
    std::string log_text(std::string_view header = {}) const;

    // CRC system "story".
    void hash(StateHasher& h) const;

    // ---- N1 save / load (owner: n1-host; SimHost chunks "story", "story.lua", "story.bridge", "story.players") ----
    // "" when the session can be saved, else why not. Stage 2 (n2-host): nothing refuses any more (an attached
    // tactical story saves with the battle).
    std::string save_blocker() const;
    // "story" (only its current version loads): session state (T9 clock, trigger stream +
    // queued host / UI triggers, fired log, battle snapshot, LINK_TACTICAL records, planet polls, corruption mission,
    // tactical map slots, autoresolve lock) and every plot set's StoryModel, then the attached tactical story: start
    // frame, seconds per frame, the tactical plot set (identity: player, number, plots file, plot / script counts; poll
    // state; its StoryModel), the queued tactical notifications and the session-owned ObjectBridge (only when the battle
    // host passed none; the host's bridge is the host's to save). Definitions are not saved: read() runs on a session
    // start()ed with the same plot sets and fails (false) when the plot sets / scripts differ or a model refuses its data.
    // Mid-battle load (SimHost two-pass load): read() without an attached tactical story (pass 1) restores the galactic
    // part and stages the tactical identity; the next begin_battle (the battle host's rebuild) then attaches the tactical
    // story WITHOUT the battle-start trigger / STORY_*_TACTICAL dispatch and loads the saved plots file for the saved
    // player and set number; read() with the tactical story attached (pass 2) checks the identity and restores it.
    // #954: that rebuild runs no story Lua - each tactical plot script is made by name with its attachments (no require,
    // Base_Definitions, main or first resume) and read_scripts fills it from the save (lua::ScriptLoad::FromSave); a save
    // without the tactical scripts fails at "story.lua". The galactic sets are start()ed as before.
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);
    // "story.lua" (only its current version loads): every plot script's Lua state as a script block
    // (lua::write_script_block), galactic sets then the tactical set, + its service gate (rate, last service), set / script order. Without an attached tactical story the
    // saved tactical scripts are skipped (pass 1). A resumed battle's tactical scripts (nothing run, #954) are read with
    // lua::ScriptLoad::FromSave, the galactic sets' rebuilt ones with ScriptLoad::Any.
    void write_scripts(ByteWriter& w) const;
    bool read_scripts(ByteReader& r);
    // "story.bridge" / "story.players": the families shared by the story VMs (lua::ObjectBridge script state,
    // lua::LuaPlayerWorld). Written through their write / read once engine/lua provides them; until then empty and
    // read() false (pending).
    void write_bridge(ByteWriter& w) const;
    bool read_bridge(ByteReader& r);
    void write_players(ByteWriter& w) const;
    bool read_players(ByteReader& r);
    // "story.presentation" (N1 stage 2): the lua::PresentationLog shared by the story VMs (open / finished blocks the
    // VMs wait on, presentation state, undrained events); its write / read through write_system.
    void write_presentation(ByteWriter& w) const;
    bool read_presentation(ByteReader& r);

private:
    struct Script;
    struct Set;
    void route(const StoryTrigger& t);
    std::vector<std::pair<std::string, lua::StoryNotification>> notifications(const StoryTrigger& t) const;
    std::vector<lua::StoryEvent> trigger_events(const StoryTrigger& t) const;  // the story events a trigger raises, in order
    void raise(const std::vector<lua::StoryEvent>& events, std::string_view via);  // to the galactic sets that hear them, set by set
    std::string planet_type_name(uint32_t planet) const;
    void poll(size_t set);
    // one created object for the load-time CONSTRUCT notifications (starting forces, captured when start() begins;
    // in retail L8 order, planet by planet).
    struct LoadConstruct {
        PlanetIndex planet = 0;
        uint32_t type = 0;
    };
    std::vector<LoadConstruct> starting_forces() const;
    int32_t planet_owner(PlanetIndex planet) const;  // the CONSTRUCT filter's owner (kNoPlayer: none)
    // the load-time story pass at the end of start() (header comment): starting-force CONSTRUCT, then
    // STORY_TECH_LEVEL per player; the stream the load rewards raise is routed after each step.
    void load_pass(const std::vector<LoadConstruct>& forces);
    // STORY_CONSTRUCT (+ STORY_CONSTRUCT_LEVEL for a starbase type) for `type` created at `planet`, judged by the planet
    // owner `owner` (legacy docs/re/STORY.md §5, 0x326cd0; legacy docs/re/A2K_T07_STORY_LOAD_RE.md §3, §5).
    void construct_notifications(int32_t owner, PlanetIndex planet, uint32_t type,
                                 std::vector<std::pair<std::string, lua::StoryNotification>>& out) const;
    void dispatch_construct(PlanetIndex planet, uint32_t type, int32_t owner);  // every plot set, no log
    void route_load_events();               // drain + route the galactic stream inside the load pass
    void collect_all(std::string_view via);  // collect() for every galactic plot set, set order
    std::shared_ptr<StorySession*> self_;   // the sim's spawn hook reaches this session through it
    void collect(size_t set, std::string_view via);  // log new fired entries, drain script errors
    void apply_reward(Set& s, uint32_t plot, const std::string& type, const std::vector<std::string>& params);
    void dispatch_reward(Set& s, const std::string& type, const std::vector<std::string>& params);
    void invade_planet_reward(int32_t plot_player, PlanetIndex planet, const std::string& company);  // a1h t04
    void service_script(size_t set, Script& sc, uint64_t frame, double seconds);
    StoryTrigger translate(const galactic::GalacticEvent& e) const;
    std::string faction_name(int32_t player) const;
    void lua_note(const Script& sc, std::string_view what);

    galactic::GalacticSim* sim_;
    objects::ObjectStore* store_;
    const objects::GameObjectTypes* types_;
    GameRandom* rng_;
    const FileProvider* files_ = nullptr;
    std::map<std::string, uint32_t> lightning_frames_;  // #51 t03: lightning_block_table(*files_)
    lua::GlobalValueStore* global_values_ = nullptr;  // Int-final: StoryStart::global_values
    ParallelFor lua_gc_pf_ = serial_for;               // OPT2 t04
    // Lua families shared by every VM of the session (declared before sets_: the VMs go first).
    struct Families;
    std::unique_ptr<Families> lua_;
    // (the galactic mode's plot table, lua::StoryTable over the galactic sets' models, lives in Families.)
    std::vector<std::unique_ptr<Set>> sets_;
    std::vector<StoryTrigger> triggers_;
    std::vector<StoryTrigger> pending_host_;
    std::vector<StoryTrigger> pending_ui_;
    std::vector<uint8_t> destroyed_seen_;  // per planet row: destroyed flag at the last poll (PLANET_DESTROYED)
    bool destroyed_init_ = false;
    void poll_planets(std::vector<StoryTrigger>& batch);
    void add_unit_names(objects::ObjectHandle h, std::vector<std::string>& out) const;
    std::vector<galactic::GalacticEvent> scratch_;
    // ---- wave 2a ----
    struct Battle;    // last battle snapshot (begin_battle), consumed by the result routing
    struct Tactical;  // attached tactical story
    std::unique_ptr<Battle> battle_;
    std::unique_ptr<Tactical> tactical_;
    std::vector<StoryLinkedTactical> linked_;
    std::vector<int32_t> owner_seen_;  // per planet row: owner at the end of the previous service (INVASION_BOUNCED)
    std::vector<std::string> tactical_headers_;  // log_text header line per tactical plot set loaded
    int32_t corruption_player_ = -1, corruption_type_ = -1;  // wave 2b: pending corruption mission
    std::string tactical_map_[2];                              // S4: SET_TACTICAL_MAP land / space slots
    std::function<void(bool, int32_t)> enable_fow_;            // fog follow-up: ENABLE_FOW reward hook
    std::function<std::string()> weather_objective_;           // #1347: the sandbox list's weather line
    std::function<bool(std::string_view, std::string&)> text_lookup_;  // set_text_lookup
    std::function<void(bool, int32_t)> enable_victory_;        // story t06 wiring: ENABLE_VICTORY (tactical plots)
    std::function<void(const std::string&, bool)> victory_;    // story t06 wiring: VICTORY (tactical plots)
    std::function<void(int, const std::vector<galactic::GalacticEvent>&)> drain_tap_;  // OI host
    std::function<void(const std::vector<galactic::GalacticEvent>&)> scoring_tap_;    // q6 t09
    std::function<void(const StorySwitchControl&)> switch_control_;               // q6: SWITCH_CONTROL reward hook
    // STY1 lane B
    galactic::StoryGates gates_;
    StoryTutorialState tutorial_;
    std::vector<uint8_t> reinforce_off_;  // per player: DISABLE_REINFORCEMENTS (1 = disabled); sized on first write
    std::vector<uint8_t> retreat_off_;    // per player: DISABLE_RETREAT (1 = cannot retreat), ui2 t06 (save v5); sized on first write
    std::optional<StoryLoadCampaign> load_campaign_;
    std::function<void(const std::string&, const std::vector<std::string>&)> tactical_reward_;
    // The reward being applied (apply_reward).
    struct RewardSource {
        int32_t player = -1;  // the player of its plot
        std::string planet;   // the planet (type name) of the notification that fired its event (STATISTIC_CHANGE without P3)
    };
    RewardSource reward_;
    // definition edits (PICK_PLANET, RANDOM_STORY) and the RANDOM_STORY plot counter.
    std::vector<DefinitionEdit> def_edits_;
    // What each applied edit changed (parallel to def_edits_; not saved: a load rebuilds it as it applies): a PICK_PLANET
    // substitution's previous parameter texts, model = the galactic set's index in sets_ or kTacticalModel.
    struct EditChange {
        uint32_t model = 0, plot = 0, event = 0, index = 0;
        bool reward = false;
        std::string before;
    };
    static constexpr uint32_t kTacticalModel = 0xFFFFFFFFu;
    std::vector<std::vector<EditChange>> def_undo_;
    size_t tactical_applied_ = 0;  // the tactical edits of def_edits_ (in order) applied to the attached tactical set
    uint32_t random_story_count_ = 0;
    // mcx6 RANDOM_STORY's own stream (STORY_REWARDS_GALACTIC §1.15 [port]): retail draws its unsynced RNG; the port's
    // generated plots are sim state (hashed, saved), so they draw from this generator, seeded from the synced RNG's state
    // (no draw) at the first RANDOM_STORY, saved (story save v8) and hashed with the edits. Unused (and absent from the
    // hash) until a RANDOM_STORY fires.
    SimRng random_story_rng_;
    void pick_planet(const std::vector<std::string>& params);
    void random_story(Set& s);
    // Applies one edit (`undo` gets what it changed, `log` PICK_PLANET's "EVENT ..." lines); false = cannot be applied.
    bool apply_definition_edit(const DefinitionEdit& e, std::vector<EditChange>* undo, std::vector<std::string>* log = nullptr);
    void undo_definition_edit(const DefinitionEdit& e, const std::vector<EditChange>& undo);
    void add_definition_edit(DefinitionEdit e, std::vector<std::string>* log = nullptr);  // applied, then kept
    void drop_tactical_edits();  // the battle's tactical plot set goes
    void sync_gates();
    PlanetIndex reward_planet(const std::string& type_name) const;  // first row whose planet type is named so, else invalid
    // apply_reward's handlers, one per Reward_Type name (reward_handlers() in story_session_rewards.cpp). The STY1 families
    // (galactic, tutorial, Underworld rules, tactical) are defined in src/story_rewards_apply.cpp; a tactical-set reward is
    // one whose Set is the attached tactical story's.
    using RewardFn = void (StorySession::*)(Set& s, const std::string& type, const std::vector<std::string>& params);
    struct RewardHandler {
        std::string_view name;
        RewardFn fn;
    };
    static std::span<const RewardHandler> reward_handlers();
    bool tactical_set(const Set& s) const;    // `s` is the attached tactical story's set
    void reward_set_tech_level(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_credits(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_link_tactical(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_fow(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_switch_control(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_victory(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_set_tactical_map(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_give_black_market(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_sabotage_structure(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_invade_planet(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_lock_unit(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_buildable_unit(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_buildable(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_remove_corruption(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_reveal_planet(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_reveal_all_planets(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_galactic_reveal(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_set_planet_visibility_level(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_disable_buildable(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_unique_unit(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_set_max_tech_level(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_disable_autoresolve(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_restrict_autoresolve(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_trigger_ai(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_pick_planet(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_random_story(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_set_planet_restricted(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_planet_faction(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_force_respawn(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_remove_unit(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_new_power_for_all(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_move_fleet(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_disable_direct_invasion(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_set_planet_spawn(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_set_weather(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_switch_sides(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_statistic_change(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_force_retreat(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_load_campaign(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_tutorial_player(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_finished_tutorial(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_disable_event(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_skirmish_rules(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_reset_galactic_filters(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_set_sandbox_objectives(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_invasion(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_restrict_sabotage(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_restrict_corruption(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_fleet_combine(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_bounty_collection(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_campaign_victory_movie(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_sabotage(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_enable_combat_cinematic(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_restrict_black_market(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_restrict_all_abilities(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_disable_reinforcements(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_disable_retreat(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_change_owner(Set& s, const std::string& type, const std::vector<std::string>& params);
    void reward_planet_flag(const std::string& type, const std::vector<std::string>& params, uint8_t bit, bool invert);
    void reward_global_flag(const std::vector<std::string>& params, bool& field);
    struct Sty1Save {
        galactic::StoryGates gates;
        StoryTutorialState tutorial;
        std::vector<uint8_t> reinforce_off;
        std::vector<uint8_t> retreat_off;
    };
    void write_sty1(ByteWriter& w) const;
    static bool read_sty1(ByteReader& r, Sty1Save& out);
    void hash_sty1(StateHasher& h) const;
    void note(const std::string& text) { lua_messages_.push_back(std::to_string(frame_) + " story: " + text); }
    bool autoresolve_disabled_ = false;              // OI galactic: story lock global flag (+0x41)
    std::vector<PlanetIndex> autoresolve_planets_;   // OI galactic: story lock planet list (+0x308), insertion order
    std::vector<int32_t> comp_local_, comp_other_;   // the orbit record (+0x90 / +0xa8), Ship_Class values
    std::function<bool(int32_t, const std::vector<objects::ObjectHandle>&)> raid_test_;  // Enter Param7
    // the Enter-family fleet fields of a notification (legacy docs/re/STORY.md §5 "Enter family match") for `fleets` (the
    // dispatched fleet, or the owner's fleets in orbit when it merged on arrival) and the P4 orbit names of `planet`.
    void enter_fleet(lua::StoryNotification& n, const std::vector<uint32_t>& fleets, int32_t owner) const;
    void orbit_names(PlanetIndex planet, std::vector<std::string>& out) const;
    void route_corruption_mission(int32_t winner, uint64_t frame);
    void collect_set(Set& s, uint32_t number, std::string_view via);  // + the other galactic sets
    void collect_one(Set& s, uint32_t number, std::string_view via);
    void service_script_in(Set& s, uint32_t number, Script& sc, uint64_t frame, double seconds);
    void start_threads_at_load(Set& s, uint32_t number, Script& sc, double seconds);  // q6: the first resume (header comment)
    void service_tactical(uint64_t frame);
    void service_sandbox(uint64_t frame);  // the sandbox spawner objectives (MCX4_GAL2_RE_ANSWERS Q5)
    void route_tactical(uint64_t frame);
    void poll_tactical();
    // number_override: the set number of a resumed battle (N1 stage 2); default = after the galactic sets and headers.
    // from_save (#954): a resumed battle's set - its scripts are made by name and run nothing (read_scripts fills them).
    // Files that add no plot because they do not load are left out; false when none of a non-empty list is kept.
    bool load_tactical(const std::vector<TacticalPlots>& files, int32_t player, std::vector<std::string>* diagnostics,
                       uint32_t number_override = UINT32_MAX, bool from_save = false);
    // #1214: sandbox_standard.xml joins the tactical plot set (made, owned by `player`, when there is none). False when
    // the data has no such file or it does not load.
    bool add_sandbox_plot(int32_t player, std::vector<std::string>* diagnostics, uint32_t number_override = UINT32_MAX,
                          bool from_save = false, std::string_view file = "sandbox_standard.xml");
    // #1239 (0x32bd10 [H]): the sandbox plot's objective 2 from the map's secondary structure type.
    void build_sandbox_objective_2(Set& s, uint32_t secondary_type);
    // #1214 (SET_SANDBOX_OBJECTIVES 0x32bd10): the sandbox plot's objective 1 (win the battle) and the protect / kill
    // leader objectives 3 / 4, written into its events and enabled.
    void build_sandbox_objectives(Set& s);
    // ---- N1 stage 2 (n2-host): mid-battle load (read() pass 1 stages, begin_battle resumes) ----
    struct TacticalResume {
        bool has_set = false;
        int32_t player = -1;
        uint32_t number = 0;
        std::vector<TacticalPlots> files;
        std::string sandbox_plot;  // #1214
        // the sandbox spawner objectives (Tactical::sandbox*)
        bool sandbox = false, sandbox_built = false;
        int32_t sandbox_player = -1;
        std::vector<uint32_t> sandbox_types;
        std::vector<uint8_t> sandbox_paid;
    };
    std::unique_ptr<TacticalResume> resume_tactical_;
    void attach_tactical(const StoryBattleStart& s, uint64_t frame);  // tactical_ for a battle (begin_battle)
    std::vector<StoryLogEntry> log_;
    std::vector<std::string> lua_messages_;
    std::vector<std::string> lines_;  // "T ..." / "F ..." lines in happening order (log_text)
    uint64_t frame_ = 0;
    double seconds_ = 0.0;
    uint64_t script_runs_ = 0;  // #954: script_runs()
};

}  // namespace alamo::sim
