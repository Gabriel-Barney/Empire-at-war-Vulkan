#pragma once

#include <optional>

#include "alamo/sim/battle_visuals_state.hpp"
#include "alamo/sim/campaign_battles.hpp"

namespace alamo::sim {

struct BattleFog {
    bool active = true, render = true;
};

// Borrowed for one tactical push. Installed callbacks capture the galaxy, never this short-lived input.
struct BattleStartInputs {
    const BattleCatalog& catalog;
    galactic::GalacticSim& galaxy;
    const galactic::ConflictRules& rules;
    const galactic::BattleRequest& request;
    const BattleConfig& config;
    BattleFog fog{};
    bool rebuilding = false;
    std::vector<uint32_t> pad_types;

    static ModeKind mode_for(const galactic::BattleRequest& request);
    ModeKind kind() const { return mode_for(request); }
    std::unique_ptr<TacticalBattle> create(const ParallelFor& pf) const;
    void services(TacticalBattle& battle, const CampaignBattleOptions& options, BattleVisuals::BackgroundStart background) const;
    void bind_galaxy(TacticalBattle& battle);
};

// The conflict info is consumed before pop releases the owning battle.
struct BattleOutcome {
    galactic::BattleResult result;
    std::vector<BattleHostState::RemovalRecord> losses;
    const galactic::ConflictInfo& conflict;
    uint32_t frames;
    std::vector<int64_t> bounty;
    bool automatic;
};

struct BattleEndActions {
    std::function<int32_t(const galactic::BattleResult&, const galactic::ConflictManager::ReportLoss&)> resolve;
    std::function<void(int32_t)> notify;
    std::function<std::optional<BattleFog>()> fog;
    std::function<void()> pop;
    std::function<void(const galactic::BattleResult&, bool)> commit;
};

struct BattleWriteback {
    std::vector<BattleHostState::RemovalRecord>& losses;
    CampaignBattles::LastBattleEnd& end;
    bool& fog_active;
    bool& fog_render;

    void apply(BattleOutcome outcome, const BattleEndActions& actions);
};

}  // namespace alamo::sim
