#pragma once

#include <optional>

#include "alamo/core/parallel.hpp"
#include "alamo/galactic/conflict_types.hpp"
#include "alamo/sim/battle_visuals_state.hpp"
#include "alamo/sim/campaign_battles.hpp"

namespace alamo::galactic {
struct ConflictRules;
}  // namespace alamo::galactic

namespace alamo::sim {
class GalacticMode;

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

// #1818 (0x3639d0, 0x485b50 [H]): the results screen of a campaign battle opens on the galactic mode and reads the table
// that only galactic deaths fill. So it lists the companies, ships and stations the battle cost, not single soldiers or a
// carrier's fighters. Read before the battle is written back, while the lost units still exist. Without a galaxy (null: a
// skirmish, a map battle) the battle's own units.
std::vector<BattleHostState::RemovalRecord> battle_losses(const TacticalBattle& battle, const GalacticMode* galaxy);

// The conflict info is consumed before pop releases the owning battle.
struct BattleOutcome {
    galactic::BattleResult result;
    std::vector<BattleHostState::RemovalRecord> losses;
    const galactic::ConflictInfo& conflict;
    TacticalConclusion tactical;
    std::vector<int64_t> bounty;
    bool automatic;
};

struct BattleEndActions {
    std::function<int32_t(const galactic::BattleResult&, const galactic::ReportLoss&)> resolve;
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
