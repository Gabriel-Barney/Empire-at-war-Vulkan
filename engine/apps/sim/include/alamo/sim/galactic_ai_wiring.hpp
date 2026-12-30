// #818 (architecture roadmap #794, phase A3): the galactic AI's wiring into a session, shared by alamo_game's
// GameSession and alamo_headless's galactic runs (ai_run, save_run) instead of a copy in each.
//
// A session owns one GalacticAiWiring, declared before its SimHost (the host's CRC registry, controllers and save
// participants capture the world, so the world outlives the host). The session calls, in its own order:
//
//   1. wire_battle_options  before CampaignBattles is built: the battle hooks into the AI (land-battle budget, object
//                           removals, optionally the galactic resolver). Each does nothing while there is no world.
//   2. wire_conflicts       right after CampaignBattles::attach: the auto-resolve survival roll.
//   3. start                the world: built, story attached, plans loaded and started, registered with the host, its
//                           T7 controllers installed. A session without a galactic AI never calls it.
//
// The steps keep the order every host had; the options name what differs between hosts. Nothing here reads or writes
// sim state beyond what the hosts did themselves
// (docs/DECISIONS.md "Testable seams in apps/sim").
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "alamo/ai/galactic_ai.hpp"
#include "alamo/ai/tactical/tactical_credits.hpp"

namespace alamo {
class FileProvider;
}
namespace alamo::galactic {
class GalacticSim;
}
namespace alamo::objects {
class GameObjectTypes;
}

namespace alamo::sim {
class SimHost;
class CampaignBattles;
struct CampaignBattleOptions;

// What start() builds the world from and how it hooks it in. The pointers must outlive the world.
struct GalacticAiStart {
    SimHost* host = nullptr;
    galactic::GalacticSim* gs = nullptr;  // host->start_galactic's sim
    CampaignBattles* battles = nullptr;   // attached; its conflicts are the AI's TimeSince* stamps and busy flag
    const objects::GameObjectTypes* types = nullptr;
    const FileProvider* files = nullptr;
    const ai::AiDefinitions* defs = nullptr;
    const ai::EquationSet* equations = nullptr;
    const std::vector<ai::GalacticAiTypeInfo>* type_info = nullptr;
    const std::vector<std::string>* plan_files = nullptr;
    // The session's AI players and options. start() sets the host's job-system fan-outs and background start on its copy.
    ai::GalacticAiConfig config;
    // The players that get a T7 controller, in this order (the host calls controllers in player index order).
    std::vector<int32_t> controlled_players;
    // The galaxy's neutral player (GalacticSim::neutral_player) gets none even when it is listed.
    bool skip_neutral_player = false;
    // A controller does nothing for a player without an AI (one can get an AI later from a SWITCH_CONTROL reward).
    // false: every controller calls update_player.
    bool skip_players_without_ai = true;
    // With a story running: the story's player world goes to the AI (story Find_Path, story AI requests).
    bool attach_story_world = false;
    // With a story running: the plot scripts' EvaluatePerception answers from the AI's equations and token resolver.
    bool story_perception = false;
    // The AI's save chunk ("ai") on the host.
    bool save_participant = false;
};

class GalacticAiWiring {
public:
    GalacticAiWiring() = default;
    GalacticAiWiring(const GalacticAiWiring&) = delete;
    GalacticAiWiring& operator=(const GalacticAiWiring&) = delete;

    // 1. The battle options' AI hooks. `players`: the galaxy's player count (the land-battle budget rows).
    // `galactic_resolver`: a land battle's Evaluate_In_Galactic_Context / Release_Credits_For_Tactical read the AI's
    // world (alamo_game; the headless runs leave it unset).
    void wire_battle_options(CampaignBattleOptions& bo, size_t players, bool galactic_resolver);
    // 2. The auto-resolve survival roll -> the AI's survival learning (STRATEGIC_GAPS 1.1).
    void wire_conflicts(CampaignBattles& battles);
    // 3. Builds and starts the world. False when the plans did not load or the AI did not start (`diagnostics` says why);
    // the world is then left built but not registered with the host, for the caller to drop or keep.
    bool start(const GalacticAiStart& s, std::vector<std::string>* diagnostics);

    ai::GalacticAiWorld* world() const { return world_.get(); }
    explicit operator bool() const { return world_ != nullptr; }
    ai::GalacticAiWorld* operator->() const { return world_.get(); }
    void reset() { world_.reset(); }

private:
    std::unique_ptr<ai::GalacticAiWorld> world_;
    std::vector<std::vector<ai::tactical::TacticalBudgetCategory>> budget_rows_;  // A1 land-battle credit transfer
};

}  // namespace alamo::sim
