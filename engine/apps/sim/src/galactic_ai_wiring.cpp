// #818: the galactic AI's wiring into a session (galactic_ai_wiring.hpp).
#include "alamo/sim/galactic_ai_wiring.hpp"
#include "story_perception.hpp"

#include <span>

#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/save_session.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/lua/players.hpp"  // q6: the story player world's perception source

namespace alamo::sim {

void GalacticAiWiring::wire_battle_options(CampaignBattleOptions& bo, size_t players, bool galactic_resolver) {
    // A2 -> A1: the AI players' galactic budget categories for the land-battle credit transfer.
    budget_rows_.assign(players, {});
    bo.tactical_budget = [this](int32_t p) -> std::span<ai::tactical::TacticalBudgetCategory> {
        if (!world_ || p < 0 || static_cast<size_t>(p) >= budget_rows_.size()) return {};
        auto& rows = budget_rows_[static_cast<size_t>(p)];
        rows.clear();
        for (const auto& r : world_->tactical_budget_rows(p)) rows.push_back({r.allowance, r.available, r.pool});
        return rows;
    };
    // battle host: battle objects leaving the mode -> the galactic AI's survival learning (0x3a8380). No world yet (or
    // none at all): nothing is recorded.
    bo.object_removed = [this](int32_t owner, uint32_t type, uint32_t original, bool survived) {
        if (world_) world_->record_object_removal(owner, type, original, survived);
    };
    // a1j t07 (A1_READINGS §38): Evaluate_In_Galactic_Context / Release_Credits_For_Tactical in a land battle read the
    // galactic AI's world (0x69e1b0).
    if (galactic_resolver)
        bo.galactic_resolver = [this]() -> const ai::TokenResolver* { return world_ ? &world_->resolver() : nullptr; };
}

void GalacticAiWiring::wire_conflicts(CampaignBattles& battles) {
    // battle host: the auto-resolve survival roll -> the galactic AI's survival learning (STRATEGIC_GAPS 1.1).
    battles.conflicts().on_survival_roll = [this](int32_t owner, uint32_t type, bool survived) {
        if (world_) world_->record_auto_resolve_survival(owner, type, survived);
    };
}

bool GalacticAiWiring::start(const GalacticAiStart& s, std::vector<std::string>* diagnostics) {
    SimHost& host = *s.host;
    ai::GalacticAiConfig cfg = s.config;
    cfg.fallback_values = host.fallback_values();
    cfg.lua_gc_pf = host.parallel_for();  // scheduled Lua collections on the host's job system
    cfg.pf = cfg.path_pf = host.parallel_for();  // #635: batched goal values, the S2 perception, the path recomputes
    cfg.background = jobs::make_background_start(host.jobs());  // background path recomputes
    SimHost* hp = &host;
    cfg.story_perception = [hp](uint32_t frame) { return story_perception(hp->story(), frame); };
    world_ = std::make_unique<ai::GalacticAiWorld>(
        *s.gs, host.galactic_mode()->primary(), s.types, s.files, host.random(), *s.defs, *s.equations, *s.type_info,
        [hp](uint8_t p, const commands::EventData& ev) { return hp->execute_direct(p, commands::CommandSource::AI, ev); },
        std::move(cfg));
    ai::GalacticAiWorld& world = *world_;
    world.set_conflicts(&s.battles->conflicts());  // TimeSince*Defender/Attacker stamps (read from the first update on)
    // Int-final: the session-wide GlobalValue table, before load_plans and start (#2037): the plan chunks and the
    // FreeStore scripts read and write it from their first line.
    world.set_global_values(host.global_values());
    // the plan scripts see the story (Get_Story_Plot, Check_Story_Flag); before load_plans builds their VMs.
    if (StorySession* story = host.story())
        world.attach_story(story->galactic_story_table(), story->first_story_model(), story->object_bridge());
    if (!world.load_plans(*s.plan_files, diagnostics) || !world.start(diagnostics)) return false;
    world.register_crc(host.crc_registry());
    if (host.story()) {
        if (s.attach_story_world) world.attach_story_world(host.story()->player_world());  // story Find_Path
        // q6: the plot scripts' EvaluatePerception (STORY_LUA: the player's galactic perception) answers from the
        // galactic AI's equations and token resolver, as the AI's own scripts do (Thrawn's Revenge's VictoryHandler /
        // StoryUtil read Max_Shipyard_Level etc. every service).
        if (s.story_perception)
            if (lua::LuaPlayerWorld* sw = host.story()->player_world())
                sw->set_perception({s.equations, &world.resolver()}, {s.equations, &world.resolver()});
    }
    // T7: the AI players' updates, player index order (SimHost calls controllers in index order).
    ai::GalacticAiWorld* w = &world;
    CampaignBattles* b = s.battles;
    const bool skip = s.skip_players_without_ai;
    for (const int32_t pi : s.controlled_players) {
        if (s.skip_neutral_player && pi == s.gs->neutral_player()) continue;
        host.set_controller(static_cast<uint8_t>(pi), [w, b, skip](SimHost& h, uint8_t p, uint64_t frame) {
            if (skip && !w->is_ai_player(p)) return;
            const GameMode* top = h.modes().top();
            const bool galactic_top = top && !top->tactical();
            const bool busy = b->conflicts().state() == galactic::ConflictState::AutoRunning;
            w->update_player(p, static_cast<int64_t>(frame), galactic_top, busy);
        });
    }
    if (s.save_participant) {  // N1 / t09: the galactic AI's chunk
        SaveParticipant part;
        part.name = "ai";
        part.write = [w](ByteWriter& bw) { write_system(*w, bw); };
        part.read = [w](ByteReader& br) { return read_system(*w, br); };
        host.add_save_participant(std::move(part));
    }
    return true;
}

}  // namespace alamo::sim
