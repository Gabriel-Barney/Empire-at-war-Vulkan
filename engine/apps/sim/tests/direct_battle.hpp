// #821: a TacticalBattle built in a test from a request and the catalog, without SimHost, CampaignBattles or the conflict
// manager. Header-only, beside battle_test_fixture.hpp (its synthetic Data, maps and galaxy setup).
//
// DirectBattle keeps what the battle reads and nothing else: a mode stack (the galaxy's mode under the battle's tactical
// mode, as in a campaign battle), the session's synced RNG and a host frame counter. The galaxy is only the participants'
// source: the request's handles point into its store and the battle reads players and factions from it. It is started
// from the caller's setup and never ticked (no conflicts, no fleet movement, no campaign).
//
// start() follows CampaignBattles::push_battle: push the tactical mode, construct the battle, set it up on the map. The
// optional host wiring push_battle adds (animation, credit hooks, pad persistence, story, AI) is left to the test.
// tick() runs one host tick's battle steps in SimHost::tick_once order: T4 tree cull, T5 mode tick, the battle tick
// (CampaignBattles::hook), T12 post tick. No commands, CRC log, scoring or story.
#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "battle_test_fixture.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/pacing.hpp"
#include "alamo/sim/tactical_battle.hpp"

namespace battle_fixture {

class DirectBattle {
public:
    // `players`: the host's player count (SimConfig::players), passed to the modes and the battle setup.
    DirectBattle(const Data& d, const galactic::GalacticSetup& setup, uint32_t seed = 2026, uint32_t players = 4)
        : d_(&d), players_(players), modes_(d.types, players) {
        random_.seed_session(seed);  // SimHost::start_game of a new session
        GameMode& g = push(ModeKind::Galactic);
        auto sim = std::make_unique<galactic::GalacticSim>(d.rules, g.primary(), random_.synced());
        ok_ = sim->start(setup, &diagnostics_);
        static_cast<GalacticMode&>(g).attach_sim(std::move(sim));
    }
    DirectBattle(const DirectBattle&) = delete;
    DirectBattle& operator=(const DirectBattle&) = delete;

    bool ok() const { return ok_; }
    const std::vector<std::string>& diagnostics() const { return diagnostics_; }
    galactic::GalacticSim& galaxy() { return *static_cast<GalacticMode&>(modes_.at(modes_.depth() - 1)).sim(); }

    // A space battle at `planet` as the conflict manager asks for one without a linked record: defender first, then
    // attacker, each with its units in orbit there (fleet order, contents order) at the start and no reserve; the
    // planet's starbase when one of the two owns it.
    galactic::BattleRequest space_request(PlanetIndex planet, int32_t attacker, int32_t defender, std::string map) {
        galactic::GalacticSim& gs = galaxy();
        galactic::BattleRequest req;
        req.info.kind = galactic::ConflictKind::Space;
        req.info.planet = planet;
        req.info.attacker = attacker;
        req.info.defender = defender;
        req.map = std::move(map);
        const galactic::PlanetState& p = gs.planets()[planet];
        req.base_level = p.starbase_level;
        if (gs.store().alive(p.starbase) && (p.starbase_owner == defender || p.starbase_owner == attacker)) req.starbase = p.starbase;
        for (const int32_t player : {defender, attacker}) {
            galactic::BattleForces f;
            f.player = player;
            for (const uint32_t fi : gs.fleets_at(planet, player))
                for (const objects::ObjectHandle h : gs.fleets()[fi].contents)
                    if (gs.store().alive(h) && h != req.starbase) f.start.push_back(h);
            req.forces.push_back(std::move(f));
        }
        return req;
    }

    // Pushes the battle's tactical mode, constructs the battle and spawns it on `map`.
    TacticalBattle& start(galactic::BattleRequest request, terrain::MapData map, BattleConfig cfg = {}) {
        const ModeKind kind = request.info.kind == galactic::ConflictKind::Space ? ModeKind::Space : ModeKind::Land;
        GameMode& m = push(kind);
        battle_ = std::make_unique<TacticalBattle>(*d_->catalog, galaxy(), d_->crules, std::move(request), cfg, pf_);
        battle_->setup(static_cast<TacticalMode&>(m), std::move(map), random_.synced(), players_, pf_);
        return *battle_;
    }

    void tick() {
        ++frame_;
        TacticalMode* tm = modes_.top_tactical();
        if (tm) tm->trees().maintain(sim_time(), pf_);  // T4
        ModeTickContext ctx;                             // T5
        ctx.global_frame = frame_;
        ctx.random = &random_;
        ctx.pf = &pf_;
        ctx.players = players_;
        modes_.update(ctx);
        if (battle_ && tm) battle_->tick(*tm, random_.synced(), pf_, sim_time(), frame_);
        modes_.post_tick();  // T12
    }

    TacticalBattle& battle() { return *battle_; }
    TacticalMode& mode() { return *modes_.top_tactical(); }
    uint64_t frame() const { return frame_; }

private:
    GameMode& push(ModeKind kind) {
        GameMode& m = modes_.push(kind);
        m.primary().bind_sync_rng(&random_.synced());  // SimHost::start_game
        return m;
    }
    double sim_time() const { return static_cast<double>(frame_) / static_cast<double>(alamo::sim::kSimTicksPerSecond); }

    const Data* d_;
    uint32_t players_;
    ParallelFor pf_ = serial_for;
    GameRandom random_;
    GameModeManager modes_;
    std::unique_ptr<TacticalBattle> battle_;
    uint64_t frame_ = 0;
    bool ok_ = false;
    std::vector<std::string> diagnostics_;
};

}  // namespace battle_fixture
