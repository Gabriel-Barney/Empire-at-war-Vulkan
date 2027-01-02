// A1 stage 2 (owner: A1 agent): CampaignBattles' tactical AI hookup (campaign_battles.hpp, battle_ai.hpp).
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/battle_read_view.hpp"

#include "alamo/core/profile.hpp"
#include "alamo/jobs/job_system.hpp"  // #109: the plan prebuild's background jobs

#include "alamo/ai/ai_lua_runtime.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/lua/players.hpp"  // TacticalGalacticContext
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/battle_script_hooks.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/story_session.hpp"

namespace alamo::sim {

// #109 (opt3f t01): the plan VMs that ai_begin's world loads, started as soon as the battle and its mode exist, with the
// values BattleAi's constructor gives the world (its store, types, files, the host RNG, the campaign flag, the mode's
// plan files). ai_begin hands them to BattleAi::start; the world builds them itself when they do not qualify.
void CampaignBattles::ai_prebuild(SimHost& host, GameMode& mode, bool space) {
    plan_prebuild_.reset();
    const TacticalAiSetup* s = opt_.tactical_ai.get();
    if (!s || !s->defs || !s->equations || !s->files) return;
    TacticalMode& tm = static_cast<TacticalMode&>(mode);
    plan_prebuild_ = ai::tactical::TacticalAiWorld::prebuild_plans(
        tm.primary(), &tm.types(), *s->files, host.random(), !opt_.battle.skirmish, *s->defs,
        space ? s->space_plans : s->land_plans,
        // Ai priority: every worker the setup leaves idle (critical work still comes first), not the background cap's half
        jobs::make_background_start(host.jobs(), jobs::Priority::Ai));
}

void CampaignBattles::ai_begin(SimHost& host, GameMode& mode) {
    ai_.reset();
    std::unique_ptr<ai::PlanPrebuild> ahead = std::move(plan_prebuild_);  // waited for and freed on every path
    if (!opt_.tactical_ai || !battle_ || !opt_.tactical_ai->defs || !opt_.tactical_ai->equations) return;
    ai_ = std::make_unique<BattleAi>(*battle_, static_cast<TacticalMode&>(mode), host, *opt_.tactical_ai);
    std::vector<std::string> diag;
    if (!ai_->start(&diag, ahead.get())) {
        log_.push_back("tactical AI: no AI participant in " + LiveBattleReadView(*battle_).battle_request()->map);
        ai_.reset();
    }
    for (std::string& d : diag) log_.push_back("tactical AI: " + d);
    // Get_Name in the AI's scripts: BattleAi's own wiring (battle_script_hooks.cpp, #816)
    // the story's Suspend_AI / GiveDesireBonus / Purge_Goals reach the tactical AI of the running battle.
    if (ai_ && host.story()) ai_->world().attach_story_world(host.story()->player_world());
    if (!ai_) return;
    if (std::optional<lua::TacticalGalacticContext> c = parent_galaxy(mode.kind())) {
        c->release_credits = ai_->lane_release_credits(std::move(c->release_credits));  // #634: a batch write with the AI lane on
        ai_->world().player_world().set_tactical_galactic(std::move(*c));
    }
}

// a1j t07 (A1_READINGS §38): the parent galaxy of the battle's scripts. Target = the battle's conflict planet (0x28a7a0 ->
// 0x28aa50: the parent's head conflict; a map battle has none). Releases (0x6147d0 [H]) draw on the player's land credit
// transfer: amount < 0 or not below what is left (saved - released) = all of it; Add_Credits with aiGain 0 (no
// Credit_Multiplier); released += amount, capped at saved. [port] A player without a transfer releases nothing.
// Evaluate_In_Galactic_Context (0x69e1b0) asks the mode manager for the parent galaxy, whichever script calls it: story
// and object scripts get the context as the AI's do, in a battle without an AI player too.
// #752: none in a skirmish battle. Retail evaluates only in a tactical mode spawned from a campaign (elsewhere the call
// warns, bind_players.cpp g_evaluate_in_galactic_context [H]); the port's skirmish galaxy is not a parent galaxy.
std::optional<lua::TacticalGalacticContext> CampaignBattles::parent_galaxy(ModeKind kind) {
    if (!opt_.tactical_ai || !opt_.galactic_resolver || opt_.battle.skirmish) return std::nullopt;
    const ai::TokenResolver* res = opt_.galactic_resolver();
    GalacticMode* g = host_->galactic_mode();
    if (!res || !g || !g->sim()) return std::nullopt;
    galactic::GalacticSim* gs = g->sim();
    lua::TacticalGalacticContext c;
    c.source.equations = opt_.tactical_ai->equations;
    c.source.resolver = res;
    const PlanetIndex planet = pending_req_.info.planet;
    c.target = !direct_ && planet < gs->planets().size() ? static_cast<int32_t>(planet) : -1;
    c.land = kind == ModeKind::Land;
    if (opt_.has_galactic_ai) {
        c.has_galactic_ai = opt_.has_galactic_ai;
    } else {
        c.has_galactic_ai = [gs](int32_t p) { return p >= 0 && static_cast<size_t>(p) < gs->players().size() && gs->players()[static_cast<size_t>(p)].ai; };
    }
    c.release_credits = [this, gs](int32_t p, double amount) {
        galactic::econ::CreditAccount* acct = gs->credit_account(p);
        if (!acct) return;
        for (CreditTransfer& ct : credits_) {
            if (ct.player != p) continue;
            const float left = ct.state.saved - ct.state.released;
            float a = static_cast<float>(amount);
            if (a < 0.0f || left <= a) a = left;
            galactic::econ::add_credits(*acct, a, false, 1.0f);
            ct.state.released = std::min(a + ct.state.released, ct.state.saved);
            return;
        }
    };
    return c;
}

void CampaignBattles::galactic_context_begin(ModeKind kind) {
    galactic_context_end();
    if (lua::LuaPlayerWorld* w = script_players(*host_))
        if (std::optional<lua::TacticalGalacticContext> c = parent_galaxy(kind)) w->set_tactical_galactic(std::move(*c));
}

void CampaignBattles::galactic_context_end() {
    if (lua::LuaPlayerWorld* w = script_players(*host_)) w->clear_tactical_galactic();
}

void CampaignBattles::ai_script_hooks(BattleScriptHookSource& src, SimHost& host) {
    src.evaluate_player = [this](std::string_view name, int32_t player, double& value) {
        if (!ai_) return false;
        ai_->lane_sync();
        auto& world = ai_->world();
        const bool human_ai = !opt_.battle.skirmish && world.player_world().is_human(player) &&
                              opt_.has_galactic_ai && opt_.has_galactic_ai(player);
        return world.evaluate_player(name, player, human_ai, value);
    };
    src.evaluate_object = [this](std::string_view name, int32_t player, objects::ObjectHandle object, double& value) {
        if (!ai_) return false;
        ai_->lane_sync();
        return ai_->world().evaluate_object(name, player, object, value);
    };
    src.prevent_ai_usage = [this, &host](objects::ObjectHandle u, bool on) {
        TacticalMode* tm = host.tactical();
        if (!ai_ || !tm || !tm->primary().alive(u)) return lua::PreventAiResult::NoAiPlayer;
        const objects::ObjectStore& s2 = tm->primary();
        return ai_->prevent_ai_usage(s2.id(u), s2.owner(u), on);  // #633: queued with the AI lane on
    };
}

void CampaignBattles::set_sweep_perception(ScriptPerception evaluate) {
    if (!story_bridge_ || ai_) return;
    story_bridge_->evaluate_player = [evaluate](std::string_view name, int32_t player, double& value) {
        return evaluate(name, player, {}, value);
    };
    story_bridge_->evaluate_object = std::move(evaluate);
}

void CampaignBattles::ai_update() {
    ALAMO_PROFILE_SCOPE("tac.ai");  // the battle's tactical AI (inside T5.battles)
    if (ai_) ai_->update();
}

void CampaignBattles::ai_end() {
    if (!ai_) return;
    ai_->end();
    ai_log_.push_back(battle_ ? LiveBattleReadView(*battle_).battle_request()->map + ": " + ai_->summary() : ai_->summary());
    for (const std::string& e : ai_->world().lua_errors()) ai_log_.push_back("  lua: " + e);
    for (const ai::tactical::TacticalAiDecision& d : ai_->world().decision_log())
        ai_log_.push_back("  " + std::to_string(d.frame) + " p" + std::to_string(d.player) + " " + d.text);
    for (const auto& [k, n] : ai_->world().stats()) {
        if (opt_.ai_stat) opt_.ai_stat(k, n);
        ai_log_.push_back("  stat " + k + " " + std::to_string(n));
    }
    // the AI's Lua VMs are freed by a background job instead of inside the battle-end tick.
    if (lua_close_wait_) lua_close_wait_();
    lua_close_wait_ = ai_->world().release_scripts();
    ai_.reset();
}

}  // namespace alamo::sim
