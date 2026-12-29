// The story event types. One definition per type (namespace story_type) names the facts its producer hands over, who hears
// it and the rule that says when a waiting plot event matches; the rules are in src/story_events.cpp.
// StoryModel::dispatch delivers a StoryEvent. Section numbers are those of legacy docs/re/STORY.md. "P1", "P2" .. =
// Event_Param1, Event_Param2 ..; an object type, planet or faction is always given by its name.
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

// The plots that hear an event, among the active plots of the story it is raised in (the galaxy's or the battle's).
enum class StoryAudience : uint8_t {
    EveryPlot,     // every player's
    PlayersPlots,  // those of the player the event is about; every player's when it names none
};

struct StoryEventInfo {
    std::string_view name;  // Event_Type, upper case
    StoryAudience audience = StoryAudience::EveryPlot;
};

// The waiting plot event a rule looks at.
struct StoryMatch {
    const std::vector<StoryParam>& params;  // [0] = Event_Param1

    std::string_view param(size_t i) const;  // trimmed; "" when absent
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
// legacy docs/re/SCRIPT_GAPS.md §4.2: P1 = one faction, compared with `name`. Empty never matches.
bool winner_matches(const StoryMatch& m, const StoryName& e);

struct StoryPlanet {
    std::string planet;
};
bool planet_is_first_param(const StoryMatch& m, const StoryPlanet& e);  // as name_is_first_param

// ---- the types -------------------------------------------------------------------------------------------------------
namespace story_type {
using enum StoryAudience;

inline constexpr StoryEventType<StoryName> kGalacticSabotage{{"STORY_GALACTIC_SABOTAGE", EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryPlanet> kRetreat{{"STORY_RETREAT", PlayersPlots}, planet_is_first_param};
inline constexpr StoryEventType<StoryName> kVictory{{"STORY_VICTORY", EveryPlot}, winner_matches};
inline constexpr StoryEventType<StoryName> kDestroyBase{{"STORY_DESTROY_BASE", EveryPlot}, name_is_first_param};

// the player's screen: every plot hears it, not only the local player's (#1459)
inline constexpr StoryEventType<StoryName> kSelectPlanet{{"STORY_SELECT_PLANET", EveryPlot}, name_is_first_param};
inline constexpr StoryEventType<StoryName> kZoomIntoPlanet{{"STORY_ZOOM_INTO_PLANET", EveryPlot}, name_is_first_param};
inline constexpr StoryEventType<StoryName> kZoomOutPlanet{{"STORY_ZOOM_OUT_PLANET", EveryPlot}, name_is_first_param};
inline constexpr StoryEventType<StoryName> kClickGui{{"STORY_CLICK_GUI", EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kSpeechDone{{"STORY_SPEECH_DONE", EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kMovieDone{{"STORY_MOVIE_DONE", EveryPlot}, name_is_first_param};
inline constexpr StoryEventType<StoryName> kMissionLost{{"STORY_MISSION_LOST", EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kBuyBlackMarket{{"STORY_BUY_BLACK_MARKET", EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kOpenCorruption{{"STORY_OPEN_CORRUPTION", EveryPlot}, name_listed};
inline constexpr StoryEventType<StoryName> kGeneric{{"STORY_GENERIC", EveryPlot}, name_listed};
// STORY_GENERIC "retreat_complete": the one name that only the retreating player's plots hear.
inline constexpr StoryEventType<StoryName> kGenericRetreatComplete{{"STORY_GENERIC", PlayersPlots}, name_listed};
}  // namespace story_type

}  // namespace alamo::lua
