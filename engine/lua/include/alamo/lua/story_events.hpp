// The story event types. One definition per type (namespace story_type) names the facts its producer hands over, who hears
// it and the rule that says when a waiting plot event matches; the rules are in src/story_events.cpp, in this order.
// StoryModel::dispatch and StoryTable::dispatch deliver a StoryEvent. Section numbers are those of legacy docs/re/STORY.md.
// "P1", "P2" .. = Event_Param1, Event_Param2 ..; an object type, planet or faction is always given by its name.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace alamo::lua {

struct StoryParam;
struct StoryEventState;

// The plots that hear an event, among the active plots of the story it is raised in (the galaxy's or the battle's).
enum class StoryAudience : uint8_t {
    EveryPlot,     // every player's
    PlayersPlots,  // those of the player the event is about; every player's when it names none
};

struct StoryEventInfo {
    std::string_view name;  // Event_Type, upper case
    uint8_t code = 0;       // retail's number (§0.1)
    StoryAudience audience = StoryAudience::EveryPlot;
};

// The waiting plot event a rule looks at.
struct StoryMatch {
    const std::vector<StoryParam>& params;  // [0] = Event_Param1
    StoryEventState& state;                 // the counters and the timer
    int32_t player = -1;                    // the plot's player
    const std::function<int32_t(int32_t player)>& faction_of;  // may be empty: a filter then compares players

    std::string_view param(size_t i) const;  // trimmed; "" when absent
    // The filter keyword in parameter `i` (`absent` without one) accepts an object of `owner`.
    bool filter_accepts(size_t i, int32_t absent, int32_t owner, bool owner_neutral) const;
};

template <class Facts>
struct StoryEventType : StoryEventInfo {
    bool (*matches)(const StoryMatch&, const Facts&) = nullptr;
};

// One raised event.
struct StoryEvent {
    // `about`: the player it is about (StoryAudience::PlayersPlots).
    template <class Facts>
    StoryEvent(const StoryEventType<Facts>& t, std::type_identity_t<Facts> facts, int32_t about = -1) : type(&t), player(about) {
        if constexpr (requires { facts.planet; }) planet = facts.planet;
        matches = [rule = t.matches, f = std::move(facts)](const StoryMatch& m) { return rule(m, f); };
    }
    bool heard_by(int32_t plot_player) const {
        return type->audience != StoryAudience::PlayersPlots || player < 0 || plot_player == player;
    }

    const StoryEventInfo* type;
    int32_t player;
    std::string planet;  // the facts' planet: a reward without a planet of its own takes it (STATISTIC_CHANGE)
    std::function<bool(const StoryMatch&)> matches;
};

// ---- facts and rules -------------------------------------------------------------------------------------------------

// Something with a name: a button, a speech, a script message, a structure type.
struct StoryName {
    std::string name;
    std::string planet = {};
};
// P1 empty, or a list with the name.
bool name_listed(const StoryMatch& m, const StoryName& e);
// P1 empty or the name; any further parameter never matches.
bool name_is_first_param(const StoryMatch& m, const StoryName& e);
// The same for a UI event, which hands over no Param1 while it has no name: any Param1 text, even blank, then fails.
bool ui_name_is_first_param(const StoryMatch& m, const StoryName& e);
// legacy docs/re/SCRIPT_GAPS.md §4.2: P1 = one faction, compared with `name`. Empty never matches.
bool winner_matches(const StoryMatch& m, const StoryName& e);

// One object. P1 = type names, P2 = how often each must come (default 1), P3 = filter on the owner (default friendly).
struct StoryObject {
    std::string name;
    std::string planet = {};
    int32_t owner = -1;
    bool owner_neutral = false;
    bool has_object = true;  // false: only a name came, which neither P2 nor P3 looks at
};
bool object_counted(const StoryMatch& m, const StoryObject& e);

struct StoryPlanet {
    std::string planet = {};
};
bool planets_counted(const StoryMatch& m, const StoryPlanet&);        // P1 = how many
bool planet_is_first_param(const StoryMatch& m, const StoryPlanet& e);  // as name_is_first_param

// The Enter family (§5 "Enter family match", 0x454a90 / 0x465380 / 0x451e20 / 0x452170): a fleet at a planet. P1 planets,
// P2 filter on the owner (default none), P3 types that must all be in the fleet, P4 types of which one must be in orbit,
// P5 hidden fleets count too, P6 the fleet has nothing but the P3 units, P7 raid fleets only (P3, P5, P6 then unread).
struct StoryFleet {
    std::string planet = {};  // "" matches nothing
    int32_t owner = -1;
    bool owner_neutral = false;
    std::vector<std::string> units = {};        // the fleet's unit types and their team members
    std::vector<std::string> orbit_units = {};  // the same of every fleet in orbit, any owner
    int32_t direct = 0;                    // the fleet's direct content count (P6)
    bool hidden = false;                   // it has contents and all of them are hidden (0x3a9760)
    bool raid = false;                     // the Raid_Force_* test (0x432e20)
    bool no_fleet = false;                 // no fleet came with the event: only P1 and P4 are tested
};
bool fleet_matches(const StoryMatch& m, const StoryFleet& e);

// [port] P1 a unit type among those that moved, P2 the planet; each empty = any.
struct StoryMove {
    std::string planet = {};
    std::vector<std::string> units = {};
};
bool move_matches(const StoryMatch& m, const StoryMove& e);

// legacy docs/re/A2K_T07_STORY_LOAD_RE.md §3.1 (0x4543b0 / 0x455db0): P1 planets, P2 <= the type's Base_Level (unsigned), P3 GROUND
// or SPACE (absent or another word: either [L]).
struct StoryBaseLevel {
    std::string planet = {};
    int32_t base_level = 0;
    bool starbase = false;  // else a ground base
};
bool base_level_reached(const StoryMatch& m, const StoryBaseLevel& e);

// StoryEventDestroyClass (legacy docs/re/SCRIPT_GAPS.md §4.5, 0x454780). P1 = type names, each with a counter from P3 (default 1).
// Without P2 the first P1 entry of that type counts down and there is no filter. With P2 (planet names) the first one that
// is the planet and passes the P4 filter on the planet's owner (default none) counts down instead; a battle's deaths carry
// no planet and never match then.
struct StoryDeath {
    std::string name;
    std::string planet = {};
    bool at_planet = false;  // the object was in a container chain that reaches `planet`
    int32_t planet_owner = -1;
    bool planet_owner_neutral = false;
};
bool death_counted(const StoryMatch& m, const StoryDeath& e);

// §5 "Battle composition" (match 0x455a50, parse 0x466f40): P1 = how many battles; P2 = GROUND, SPACE or EITHER (default; an
// unknown word reads GROUND). P3 with 2 or more values tests a space battle's ships: the first value is the test, the rest
// are Ship_Class values. P4 = planets: a battle elsewhere still counts, but does not fire.
struct StoryBattleResult {
    std::string planet = {};
    int32_t location = 0;  // 1 land, 2 space
    // the Ship_Class of each ship at the last space conflict decision (-1 = none): the machine's local player's, the others'
    std::vector<int32_t> local_classes = {};
    std::vector<int32_t> other_classes = {};
    int32_t local_player = -1;
};
bool battles_counted(const StoryMatch& m, const StoryBattleResult& e);

// legacy docs/re/SCRIPT_GAPS.md §4.1 (0x455710): P1 = the Story_Plots file the session loads for the plot's player, P2 = planets
// (empty, or a battle without a planet: any).
bool battle_begins(const StoryMatch& m, const StoryPlanet& e);

// legacy docs/re/L1_S4_REMAINING.md §4.4 (0x455130): P1 = planets, P3 = GROUND / LAND 0, SPACE 1, EITHER 2 (never equal [M]) or a
// number (absent: 0), P2 = hero types, of which one must be at the planet.
struct StoryBattleMap {
    std::string planet = {};
    bool space = false;
    // the index-th galactic object of that type is at the planet; retail indexes the objects by the place in P2
    std::function<bool(std::string_view type, size_t index)> hero_at_planet = {};
};
bool battle_map_matches(const StoryMatch& m, const StoryBattleMap& e);

// legacy docs/re/SCRIPT_GAPS.md §4.7 (0x4544e0): P1 = planets (empty never matches), P2 = the corruption keyword (default any).
struct StoryCorruption {
    std::string planet = {};
    int32_t type = -1;  // -1 none, 0 INTIMIDATION .. 7 BONDED_CITIZENS
};
bool corruption_matches(const StoryMatch& m, const StoryCorruption& e);

struct StoryTechLevel {
    int32_t level = 0;
};
bool tech_level_reached(const StoryMatch& m, const StoryTechLevel& e);  // P1 = the level; -1 = any change [M]

struct StoryCredits {
    double credits = 0.0;
};
bool credits_compare(const StoryMatch& m, const StoryCredits& e);  // P1 = the amount, P2 = the comparison (default >)

// ---- the types -------------------------------------------------------------------------------------------------------
namespace story_type {
using enum StoryAudience;

// fleets and planets
inline constexpr StoryEventType<StoryFleet> kEnter{{"STORY_ENTER", 0x01, EveryPlot}, fleet_matches};
inline constexpr StoryEventType<StoryFleet> kLandOn{{"STORY_LAND_ON", 0x02, EveryPlot}, fleet_matches};
inline constexpr StoryEventType<StoryFleet> kFleetBounced{{"STORY_FLEET_BOUNCED", 0x31, EveryPlot}, fleet_matches};
inline constexpr StoryEventType<StoryFleet> kInvasionBounced{{"STORY_INVASION_BOUNCED", 0x33, PlayersPlots}, fleet_matches};
inline constexpr StoryEventType<StoryFleet> kPlanetDestroyed{{"STORY_PLANET_DESTROYED", 0x17, EveryPlot}, fleet_matches};
inline constexpr StoryEventType<StoryMove> kMove{{"STORY_MOVE", 0x0d, EveryPlot}, move_matches};
inline constexpr StoryEventType<StoryMove> kDeploy{{"STORY_DEPLOY", 0x0c, EveryPlot}, move_matches};
inline constexpr StoryEventType<StoryObject> kConquer{{"STORY_CONQUER", 0x03, EveryPlot}, object_counted};
inline constexpr StoryEventType<StoryPlanet> kConquerCount{{"STORY_CONQUER_COUNT", 0x0f, EveryPlot}, planets_counted};
inline constexpr StoryEventType<StoryCorruption> kCorruptionChanged{{"STORY_CORRUPTION_CHANGED", 0x36, EveryPlot}, corruption_matches};
inline constexpr StoryEventType<StoryName> kGalacticSabotage{{"STORY_GALACTIC_SABOTAGE", 0x39, EveryPlot}, name_listed};

// construction, deaths, a player's figures
inline constexpr StoryEventType<StoryObject> kConstruct{{"STORY_CONSTRUCT", 0x04, EveryPlot}, object_counted};
inline constexpr StoryEventType<StoryBaseLevel> kConstructLevel{{"STORY_CONSTRUCT_LEVEL", 0x05, EveryPlot}, base_level_reached};
inline constexpr StoryEventType<StoryDeath> kDestroy{{"STORY_DESTROY", 0x06, EveryPlot}, death_counted};
inline constexpr StoryEventType<StoryObject> kDefeatHero{{"STORY_DEFEAT_HERO", 0x12, EveryPlot}, object_counted};
inline constexpr StoryEventType<StoryTechLevel> kBeginEra{{"STORY_BEGIN_ERA", 0x09, PlayersPlots}, tech_level_reached};
inline constexpr StoryEventType<StoryTechLevel> kTechLevel{{"STORY_TECH_LEVEL", 0x0a, PlayersPlots}, tech_level_reached};
inline constexpr StoryEventType<StoryCredits> kAccumulate{{"STORY_ACCUMULATE", 0x0e, PlayersPlots}, credits_compare};

// a battle begins or ends (SPACE / LAND_TACTICAL go through the one table every player's plots share: StoryTable::dispatch)
inline constexpr StoryEventType<StoryPlanet> kSpaceTactical{{"STORY_SPACE_TACTICAL", 0x18, EveryPlot}, battle_begins};
inline constexpr StoryEventType<StoryPlanet> kLandTactical{{"STORY_LAND_TACTICAL", 0x19, EveryPlot}, battle_begins};
inline constexpr StoryEventType<StoryBattleMap> kLoadTacticalMap{{"STORY_LOAD_TACTICAL_MAP", 0x2d, EveryPlot}, battle_map_matches};
inline constexpr StoryEventType<StoryName> kVictory{{"STORY_VICTORY", 0x2f, EveryPlot}, winner_matches};
inline constexpr StoryEventType<StoryBattleResult> kWinBattles{{"STORY_WIN_BATTLES", 0x13, PlayersPlots}, battles_counted};
inline constexpr StoryEventType<StoryBattleResult> kLoseBattles{{"STORY_LOSE_BATTLES", 0x14, PlayersPlots}, battles_counted};
inline constexpr StoryEventType<StoryPlanet> kRetreat{{"STORY_RETREAT", 0x15, PlayersPlots}, planet_is_first_param};
inline constexpr StoryEventType<StoryCorruption> kCorruptionMissionWon{{"STORY_CORRUPTION_TACTICAL_COMPLETE", 0x3a, EveryPlot}, corruption_matches};
inline constexpr StoryEventType<StoryCorruption> kCorruptionMissionLost{{"STORY_CORRUPTION_TACTICAL_FAILED", 0x3b, EveryPlot}, corruption_matches};

// the player's screen: every plot hears it, not only the local player's (#1459)
inline constexpr StoryEventType<StoryObject> kSelectUnit{{"STORY_SELECT_UNIT", 0x24, EveryPlot}, object_counted};
inline constexpr StoryEventType<StoryName> kSelectPlanet{{"STORY_SELECT_PLANET", 0x1a, EveryPlot}, ui_name_is_first_param};
inline constexpr StoryEventType<StoryName> kZoomIntoPlanet{{"STORY_ZOOM_INTO_PLANET", 0x1b, EveryPlot}, ui_name_is_first_param};
inline constexpr StoryEventType<StoryName> kZoomOutPlanet{{"STORY_ZOOM_OUT_PLANET", 0x1c, EveryPlot}, ui_name_is_first_param};
inline constexpr StoryEventType<StoryName> kClickGui{{"STORY_CLICK_GUI", 0x1d, EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kSpeechDone{{"STORY_SPEECH_DONE", 0x1e, EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kMovieDone{{"STORY_MOVIE_DONE", 0x30, EveryPlot}, ui_name_is_first_param};
inline constexpr StoryEventType<StoryName> kMissionLost{{"STORY_MISSION_LOST", 0x32, EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kBuyBlackMarket{{"STORY_BUY_BLACK_MARKET", 0x38, EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kOpenCorruption{{"STORY_OPEN_CORRUPTION", 0x3c, EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kGeneric{{"STORY_GENERIC", 0x21, EveryPlot}, name_listed};
// The STORY_GENERIC "retreat_complete" is the only one that just the retreating player's plots hear.
inline constexpr StoryEventType<StoryName> kGenericRetreatComplete{{"STORY_GENERIC", 0x21, PlayersPlots}, name_listed};

// inside a battle: every plot of the battle hears it, whichever player's it is
inline constexpr StoryEventType<StoryName> kDestroyBase{{"STORY_DESTROY_BASE", 0x07, EveryPlot}, name_is_first_param};
}  // namespace story_type

}  // namespace alamo::lua
