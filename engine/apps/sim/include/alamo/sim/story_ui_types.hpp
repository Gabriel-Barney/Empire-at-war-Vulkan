#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include "alamo/commands/port_subtypes.hpp"

namespace alamo::sim {

// the PortExtension subtype of the local player's story Esc (no payload; StorySession::handle_esc). Defined
// here so every host applies the same command: alamo_game (game story_ui.hpp story_esc_event) and alamo_headless's
// --story-esc-at.
inline constexpr uint16_t kStoryEscSubtype = commands::port_subtype::kStoryEsc;  // "SE"

// UI / player-action notifications (StorySession::notify_ui). Story type and evaluator (legacy docs/re/STORY.md 0.1, 5):
//   SelectUnit       STORY_SELECT_UNIT (SingleObjectName: name = the object's type, filter on its owner)
//   SelectPlanet     STORY_SELECT_PLANET   } SelectPlanet class: Param1 planet names, compared with the
//   ZoomIntoPlanet   STORY_ZOOM_INTO_PLANET} planet's type name
//   ZoomOutPlanet    STORY_ZOOM_OUT_PLANET }
//   ClickGui         STORY_CLICK_GUI        (String class: Param1 empty or names `name`; same below)
//   SpeechDone       STORY_SPEECH_DONE      (name = the speech / dialog event name)
//   MovieDone        STORY_MOVIE_DONE       (MovieDone class; Param1 = movie name)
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

}  // namespace alamo::sim
