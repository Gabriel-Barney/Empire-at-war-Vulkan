// A1 stage 2 (owner: A1 agent): CampaignBattles' tactical AI hookup (campaign_battles.hpp, battle_ai.hpp).
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/battle_read_view.hpp"

#include "alamo/core/profile.hpp"
#include "alamo/jobs/job_system.hpp"  // #109: the plan prebuild's background jobs

#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
#include "alamo/ai/ai_lua_runtime.hpp"
#include "alamo/sim/battle_ai.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/sim/battle_script_hooks.hpp"
#endif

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
#ifdef ALAMO_SIM_HAVE_STORY
    // the story's Suspend_AI / GiveDesireBonus / Purge_Goals reach the tactical AI of the running battle.
    if (ai_ && host.story()) ai_->world().attach_story_world(host.story()->player_world());
#endif
}

#ifdef ALAMO_SIM_HAVE_STORY
void CampaignBattles::ai_script_hooks(BattleScriptHookSource& src, SimHost& host) {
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
#endif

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
    for (const auto& [k, n] : ai_->world().stats()) ai_log_.push_back("  stat " + k + " " + std::to_string(n));
    // the AI's Lua VMs are freed by a background job instead of inside the battle-end tick.
    if (lua_close_wait_) lua_close_wait_();
    lua_close_wait_ = ai_->world().release_scripts();
    ai_.reset();
}

}  // namespace alamo::sim
#endif
