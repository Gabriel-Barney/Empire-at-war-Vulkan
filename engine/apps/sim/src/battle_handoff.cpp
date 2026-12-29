#include "alamo/sim/battle_handoff.hpp"
#include "alamo/sim/tactical_battle.hpp"

#include <algorithm>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/objects/game_object_types.hpp"

namespace alamo::sim {

ModeKind BattleStartInputs::mode_for(const galactic::BattleRequest& req) {
    return req.info.kind == galactic::ConflictKind::Space ? ModeKind::Space : ModeKind::Land;
}

std::unique_ptr<TacticalBattle> BattleStartInputs::create(const ParallelFor& pf) const {
    return std::make_unique<TacticalBattle>(catalog, galaxy, rules, request, config, pf);
}

void BattleStartInputs::services(TacticalBattle& battle, const CampaignBattleOptions& options,
                                 BattleVisuals::BackgroundStart background) const {
    battle.set_animation(options.animation);  // S10-int (null: no sim-owned animation)
    battle.set_clone_models(options.clone_models);  // refixf t04 (null: the battle's own, from the catalog files)
    // #109: the setup's jobs (a land map's grid and stamps, the map's animation models). Critical: they are waited for
    // within the setup, ahead of the plan prebuild's Ai jobs, which ai_begin waits for later.
    battle.set_background(std::move(background));
    battle.set_retreat_increments(options.retreat_increment_frames);  // L1 systems
    battle.set_retreat_flight_increments(options.retreat_flight_increments);  // L1 systems
    battle.set_l1_constants(options.l1_constants);  // L1 systems
    battle.set_weather_data(options.weather);       // L1 systems
    battle.set_hero_clash_data(options.hero_clash);  // s78n t06
    battle.set_l1_factions(options.l1_factions);    // L1 systems
    battle.enable_fleet_groups(options.fleet_groups);  // [port] fleet groups (off by default)
}

void BattleStartInputs::bind_galaxy(TacticalBattle& battle) {
    // AI_GALACTIC_TOKENS §9.4: the battle planet's persisted built objects (the battle applies the gate: not in a skirmish,
    // not the sandbox battle). A battle rebuilt by a save load does not recreate them (the save has the battle's objects).
    if (request.info.planet != kInvalidPlanet)
        battle.set_pad_persistence(galaxy.built_objects(request.info.planet), !rebuilding);
    // #916: a rebuilt battle adds the saved battle's start record types to its tables, not the planet's records now (a
    // build or a sale during the saved battle changed them)
    if (rebuilding) battle.set_pad_start_types(std::move(pad_types));
    // #459: the battle planet's persistent upgrade objects (the battle applies the campaign gate).
    if (const PlanetIndex up = request.info.planet; up != kInvalidPlanet) {
        galactic::GalacticSim* gs = &galaxy;
        battle.set_upgrade_tracking([gs, up](bool add, int32_t owner, uint32_t type) {
            if (add) (void)gs->add_upgrade_object(up, owner, type);
            else (void)gs->remove_upgrade_object(up, owner, type);
        });
    }
    // map1 t06 (REMAINING_GAPS 3.2 step 4): the galactic structure marker memory (pass 1 reads it, the placement updates it;
    // a battle rebuilt by a save load reads it only).
    battle.set_structure_memory(&galaxy, !rebuilding);
    // galab t03 (GALAB_ABILITIES_RE §4.3, 0x2a1eb0 -> 0x2afc10): the battle players' planet-bonus upgrades (attacker's list,
    // then defender's), each kept only when its type is affiliated with the player's faction (0x3751a0). A battle rebuilt
    // by a save load gets the types (its tables must match the saved ones) but spawns nothing (its objects are in the save).
    {
        const galactic::GalacticSim& gs = galaxy;
        const objects::GameObjectTypes& types = catalog.types();
        const auto affiliated = [&](int32_t p, uint32_t t) {  // 0x3751a0: the type lists the player's faction
            if (p < 0 || static_cast<size_t>(p) >= gs.players().size() || t >= types.size()) return false;
            const uint32_t f = gs.players()[static_cast<size_t>(p)].faction;
            if (f >= gs.rules().factions.size()) return false;
            const std::string& fname = gs.rules().factions[f].name;
            for (const uint32_t fi : types.factions(static_cast<objects::TypeIndex>(t)))
                if (fi < types.faction_names().size() && ascii_iequals(types.faction_names()[fi], fname)) return true;
            return false;
        };
        std::vector<std::pair<int32_t, uint32_t>> ups;
        for (const int32_t p : {request.info.attacker, request.info.defender})
            for (const uint32_t t : gs.player_upgrades(p, kind() == ModeKind::Space))
                if (affiliated(p, t)) ups.push_back({p, t});
        battle.set_galactic_upgrades(std::move(ups), !rebuilding);
        // #68 (0x2a1eb0 after the 0x2afc10 calls [H]): then, player by player, each type of the player's per-planet list
        // for the battle planet (0x281620 / 0x281760, list order) that is affiliated with the player's faction (0x3751a0)
        // and has DUMMY_UPGRADE (0x65) in the generic behaviours or the battle mode's (0x370320 with -1, then the mode).
        // [port] Retail walks every galactic player; the port spawns for the two battle players only, in ascending player
        // index, as the pad persistence does: a third player has no place in the port's battle. #542: the other players'
        // types (same filter, player order) go to the battle as absent upgrades, whose Bounty_On_Faction abilities count in
        // the kill bounty without an object (the Racketeering salvage of a non-fighting Underworld allied with a fighter).
        std::vector<std::pair<int32_t, uint32_t>> corrupt;
        const objects::BehaviorTypeId dummy = objects::behavior_type_id("DUMMY_UPGRADE");
        const objects::BehaviorSet mode_set = kind() == ModeKind::Space ? objects::BehaviorSet::Space : objects::BehaviorSet::Land;
        const PlanetIndex planet = request.info.planet;
        const int32_t lo = std::min(request.info.attacker, request.info.defender);
        const int32_t hi = std::max(request.info.attacker, request.info.defender);
        std::vector<std::pair<int32_t, uint32_t>> absent;
        for (int32_t p = 0; planet != kInvalidPlanet && p < static_cast<int32_t>(gs.players().size()); ++p) {
            for (const uint32_t t : gs.planet_upgrades(p, planet)) {
                if (!affiliated(p, t)) continue;
                const auto ti = static_cast<objects::TypeIndex>(t);
                if (dummy != objects::kNoBehavior &&
                    (types.has_behavior(ti, objects::BehaviorSet::Generic, dummy) || types.has_behavior(ti, mode_set, dummy)))
                    (p == lo || p == hi ? corrupt : absent).push_back({p, t});
            }
        }
        battle.set_corruption_upgrades(std::move(corrupt));
        battle.set_absent_upgrades(std::move(absent));
    }
    {  // battle host: TacticalBuild charges / TacticalSell refunds spend the galactic account.
        // #222 (legacy docs/re/A2K_T10_CREDIT_NOTIFY_RE.md): the second add hook is Add_Credits with the AI notify on
        // (the production cancel refund, the AI plan's escrow charge and refund: notify 1 in Q3 [H]). The first passes it
        // off: the build / enqueue charges and the failed-build credit-back are notify 0 in Q3 [H]; [port] the sell refund,
        // repair, bribe, income streams and cash points are not in Q3 (retail unknown) and keep it off, which only a
        // campaign battle's galactic AI budget could show (no parity metric reads it). The notify 0x4b0310 reaches only a
        // galactic mode on the mode stack (Q1 [H]): none under a skirmish or a map battle, though the port's skirmish
        // galaxy may run a galactic AI, so those pass it off too.
        galactic::GalacticSim* gsim = &galaxy;
        const bool galactic_mode = !config.skirmish && !config.map_battle;
        auto make_add_hook = [gsim](bool notify) {
            return [gsim, notify](int32_t p, float d) {
                if (p >= 0 && static_cast<size_t>(p) < gsim->players().size()) gsim->add_credits(p, d, notify);
            };
        };
        battle.set_credit_hooks(
            [gsim](int32_t p) { return p >= 0 && static_cast<size_t>(p) < gsim->players().size() ? gsim->credits(p) : 0.0f; },
            make_add_hook(false), make_add_hook(galactic_mode));
    }
    battle.set_fog_globals(fog.active, fog.render);  // fog: the original's global flag survives battles
}

std::vector<BattleHostState::RemovalRecord> battle_losses(const TacticalBattle& battle, const GalacticMode* galaxy) {
    if (!galaxy) return battle.unit_losses();
    std::vector<BattleHostState::RemovalRecord> out;
    const galactic::BattleResult& result = battle.result();
    const objects::ObjectStore& store = galaxy->sim()->store();
    const auto add = [&](objects::ObjectHandle h) {
        if (!store.alive(h)) return;
        const uint32_t type = store.type(h);
        out.push_back({store.owner(h), type, type, false});
    };
    // 0x2bff60 takes the ground buildings of a planet that falls away without a death signal (0x4b7350), so they are no loss.
    const bool planet_fell = !battle.is_space() && result.winner == battle.request().info.attacker;
    for (const objects::ObjectHandle h : result.destroyed)
        if (!planet_fell || !galaxy->sim()->is_live_ground_structure(h)) add(h);
    if (result.starbase_destroyed) add(galaxy->sim()->planets()[battle.request().info.planet].starbase);
    return out;
}

// BT §3.1 / §4.5. The battle's losses come first, then the galaxy resolver reports any additional ones.
void BattleWriteback::apply(BattleOutcome outcome, const BattleEndActions& actions) {
    losses = std::move(outcome.losses);
    if (outcome.automatic) {
        outcome.result.winner = actions.resolve(outcome.result, [this](int32_t owner, uint32_t type) {
            losses.push_back({owner, type, type, false});
        });
    }
    end.valid = true;
    end.winner = outcome.result.winner;
    end.attacker = outcome.conflict.attacker;
    end.defender = outcome.conflict.defender;
    end.frames = outcome.tactical.frames;
    end.tactical = std::move(outcome.tactical);
    end.space = outcome.conflict.kind == galactic::ConflictKind::Space;
    end.planet = outcome.conflict.planet;
    end.bounty = std::move(outcome.bounty);
    actions.notify(end.winner);
    if (const auto fog = actions.fog()) {
        fog_active = fog->active;
        fog_render = fog->render;
    }
    actions.pop();
    actions.commit(outcome.result, outcome.automatic);
}

std::optional<CampaignBattles::QuitBattle> CampaignBattles::quit_battle(int32_t loser) const {
    if (!battle_) return std::nullopt;
    const auto& info = battle_->request().info;
    QuitBattle quit;
    quit.end.valid = true;
    quit.end.attacker = info.attacker;
    quit.end.defender = info.defender;
    quit.end.winner = loser == info.attacker ? info.defender : info.attacker;
    quit.end.frames = battle_->frame();
    quit.end.space = info.kind == galactic::ConflictKind::Space;
    quit.end.planet = info.planet;
    quit.end.bounty = battle_->stats().bounty_by_player;
    quit.losses = battle_->unit_losses();
    return quit;
}

}  // namespace alamo::sim
