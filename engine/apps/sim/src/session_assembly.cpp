// #826: the session assembly (session_assembly.hpp).
#include "alamo/sim/session_assembly.hpp"

#include <utility>

#include "alamo/core/run_coverage.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflict_rules.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/story_session.hpp"

namespace alamo::sim {

SessionDataStage session_data_stage(std::vector<std::string>* diag, std::vector<std::string>* battle_diag) {
    return [diag, battle_diag](const char* name, const std::function<bool(std::vector<std::string>&)>& step) {
        const std::string_view n(name);
        const bool battle = n == "conflict rules" || n == "battle catalog";
        auto& messages = battle && battle_diag ? *battle_diag : *diag;
        const auto begin = messages.size();
        const bool ok = step(messages);
        if (auto* rec = coverage::recorder())
            for (size_t i = begin; i < messages.size(); ++i)
                rec->issue({IssueKind::LoaderDiagnostic, IssueSeverity::Warning, false, messages[i], "", kNoLayer, name});
        return ok;
    };
}

SessionDataResult load_session_data(const FileProvider& files, const SessionDataSlots& out, const SessionDataStage& stage) {
    SessionDataResult r;
    if (!stage("game database", [&](std::vector<std::string>& d) { return out.db->load(files, {}, &d); })) {
        r.failed = SessionDataResult::Failed::Database;
        return r;
    }
    if (!stage("object types", [&](std::vector<std::string>& d) { return out.raw->load(files, &d) && out.types->build(*out.raw, &files, &d); })) {
        r.failed = SessionDataResult::Failed::ObjectTypes;
        return r;
    }
    if (!stage("galactic rules", [&](std::vector<std::string>& d) {
            return galactic::load_galactic_rules(files, *out.db, *out.types, *out.rules, &d);
        })) {
        r.failed = SessionDataResult::Failed::GalacticRules;
        return r;
    }
    stage("conflict rules", [&](std::vector<std::string>& d) {  // missing parts keep their defaults
        r.conflict_rules = galactic::load_conflict_rules(files, *out.db, *out.types, *out.rules, *out.crules, &d);
        return true;
    });
    stage("battle catalog", [&](std::vector<std::string>& d) {
        *out.catalog = std::make_unique<BattleCatalog>(*out.types, &files, &out.db->constants(), &d);
        return true;
    });
    return r;
}

SessionResult assemble_session(const SessionParts& parts, const SessionInputs& in, const SessionOptions& opt,
                               const SessionHooks& hooks, std::vector<std::string>* diagnostics) {
    SessionResult r;
    const auto fail = [&r](SessionResult::Failed f) {
        r.failed = f;
        return r;
    };
    const auto mark = [&r, diagnostics] { r.failed_diag_first = diagnostics ? diagnostics->size() : 0; };
    // 1. The host, its object scripts, the host's own setup, GameScoring.
    *parts.host = std::make_unique<SimHost>(*in.types, *in.js, opt.config);
    SimHost& host = **parts.host;
    if (opt.object_script_files) host.set_object_script_files(opt.object_script_files);
    if (hooks.after_host) hooks.after_host(host);
    if (opt.scoring_script) host.set_scoring_script(opt.scoring_files, *opt.scoring_script);
    if (opt.scoring_campaign) host.set_scoring_campaign(*opt.scoring_campaign);
    // 2. The galaxy.
    mark();
    galactic::GalacticSim* gs = host.start_galactic(*in.rules, *in.setup, diagnostics);
    if (!gs) return fail(SessionResult::Failed::Galactic);
    r.gs = gs;
    mark();
    if (hooks.after_galactic && !hooks.after_galactic(host, *gs)) return fail(SessionResult::Failed::AfterGalactic);
    // The story (S4), before the battles glue or after it (story_before_battles).
    const auto start_story = [&]() -> bool {
        StoryStart st;
        st.files = in.files;
        mark();
        if (!hooks.story || !hooks.story(*gs, st)) return !opt.story_required;
        if (!host.start_story(st, diagnostics) || !host.story()) return !opt.story_required;
        r.story_started = true;
        if (hooks.after_story) hooks.after_story(host);
        return true;
    };
    if (opt.story && opt.story_before_battles && !start_story()) return fail(SessionResult::Failed::Story);
    // 3. Animation, then the battles glue.
    if (opt.animation) {
        *parts.animation = std::make_unique<SimAnimation>(*in.types, *in.files);
        (*parts.animation)->attach(host, opt.animation_crc);
    }
    CampaignBattleOptions bo = opt.battle;
    if (opt.tactical_ai) bo.tactical_ai = opt.tactical_ai;
    mark();
    if (hooks.battle_options && !hooks.battle_options(host, *gs, bo)) return fail(SessionResult::Failed::BattleOptions);
    if (opt.animation) bo.animation = parts.animation->get();
    if (parts.galactic_ai) parts.galactic_ai->wire_battle_options(bo, gs->players().size(), opt.galactic_resolver);
    *parts.battles = std::make_unique<CampaignBattles>(host, *in.crules, *in.catalog, opt.map_loader, std::move(bo));
    CampaignBattles& battles = **parts.battles;
    mark();
    if (!battles.attach(diagnostics)) return fail(SessionResult::Failed::Battles);
    if (parts.galactic_ai) parts.galactic_ai->wire_conflicts(battles);
    if (hooks.after_attach) hooks.after_attach(host, battles);
    if (opt.story && !opt.story_before_battles && !start_story()) return fail(SessionResult::Failed::Story);
    // 4. The galactic AI, last.
    if (opt.galactic_ai && parts.galactic_ai) {
        GalacticAiStart s = opt.galactic_ai_start;
        s.host = &host;
        s.gs = gs;
        s.battles = &battles;
        std::vector<std::string> wd;  // kept only when the AI does not start (its warnings otherwise go nowhere, as before)
        if (!parts.galactic_ai->start(s, &wd)) {
            mark();
            if (diagnostics) diagnostics->insert(diagnostics->end(), wd.begin(), wd.end());
            return fail(SessionResult::Failed::GalacticAi);
        }
        r.galactic_ai_started = true;
    }
    return r;
}

}  // namespace alamo::sim
