#pragma once
// #2041: the galactic facts the host's special / announcer / corruption-speech feedback reads (app_feedback.cpp),
// captured from the session after a tick: by the inline host itself, or on the dedicated SimOwner (LiveStoryBatch) so
// the main thread presents them without the galaxy. Presentation only: capturing takes the session's presentation
// event queues (take_special_events / take_announce_events), never sim state.
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "alamo/core/galaxy.hpp"
#include "alamo/galactic/galactic_events.hpp"

namespace alamo::game {

class GameSession;

// A planet row's display name inputs (planet_label): its type, else its map row name.
struct GalacticPlanetLabel {
    uint32_t type = UINT32_MAX;
    std::string row;
};

// #62 t06: one successful galactic ability apply of the local player (GameAudioHost::galactic_activations).
struct GalacticActivationFact {
    uint32_t type = 0;            // the hero's type
    int32_t hero = 0;             // ObjectId
    std::string ability;          // the special's name
    uint64_t planet_object = 0;   // the planet's object id, 0 = none
    Vec3 planet_position{};
};

// One announce event with what the announcer needs from the galaxy at that tick.
struct GalacticAnnounceFact {
    galactic::GalacticEvent event;
    bool planet_valid = false;              // event.planet is a planet row
    GalacticPlanetLabel planet, other_planet;
    std::optional<int32_t> capture_bonus;   // PlanetOwnerChanged to the local player, bonus paid
    const char* announcement = nullptr;     // galactic_announcement (a string literal)
    bool sees_fleet = false;                // FleetDeparted of another player: fleet_visible_to_local
};

// #62 t05: a corruption speech note of the local player (CampaignBattles::corruption_speech).
struct GalacticCorruptionFact {
    uint8_t kind = 0;        // CampaignBattles::CorruptionSpeechNote::Kind
    uint32_t planet_type = 0;
    int8_t type = -1;        // CorruptionTypeEnum
};

// mcx4 t13: a production queue head with a build countdown (Build_Countdown_Timer + Build_Speech_Countdowns).
struct GalacticCountdownHead {
    uint32_t planet = 0, queue = 0;
    int32_t start = 0;
    float remaining = 0.0f;
    std::string countdowns;  // TypeInfo::build_speech_countdowns
};

struct GalacticFeedbackBatch {
    std::vector<galactic::GalacticEvent> special;     // take_special_events, in order
    std::vector<GalacticActivationFact> activations;  // of `special`
    std::vector<GalacticAnnounceFact> announce;       // take_announce_events, in order
    std::vector<GalacticCorruptionFact> corruption;
    // The state facts of the latest capture (not appended): the countdown heads and the local player's population.
    bool has_galaxy = false;
    std::vector<GalacticCountdownHead> countdowns;
    bool has_population = false;
    int32_t population_used = 0, population_capacity = 0;
    std::string local_faction;  // the local player's faction name (galactic_message's colour)

    bool empty() const noexcept {
        return special.empty() && announce.empty() && corruption.empty() && !has_galaxy;
    }
    // A later capture: its events follow these, its state facts replace these.
    void append(GalacticFeedbackBatch&& later);
};

// Takes the session's special / announce events and the corruption notes past `corruption_seen` (advanced), with the
// galaxy facts above. Main thread for the inline session, the owner thread for a dedicated one.
GalacticFeedbackBatch capture_galactic_feedback(GameSession& session, int32_t local_player, size_t& corruption_seen);

}  // namespace alamo::game
