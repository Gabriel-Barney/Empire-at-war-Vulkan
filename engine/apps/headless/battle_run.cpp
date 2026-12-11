// alamo_headless --economy --battles MODE: see battle_run.hpp.
#include "battle_run.hpp"
#include "crc_out.hpp"
#include "speech_frames.hpp"  // #655

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <memory>

#ifdef ALAMO_SIM_HAVE_BATTLES
#include "alamo/core/compat_issue.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/game/open_game_data.hpp"  // ref4 t05
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/jobs/crc_recorder.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/session_assembly.hpp"
#include "alamo/vfs/mod_environment.hpp"
#include "alamo/vfs/vfs.hpp"
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"
#endif
#endif

#ifdef ALAMO_SIM_HAVE_BATTLES
namespace {

}  // namespace

int battle_run(const MapRunOptions& opt, const std::string& data_dir, const BattleRunOptions& bopt_in) {
    using namespace alamo;
    // S10-int: "--battles MODE+anim" turns on the sim-owned animation (SimAnimation, "anim" CRC system).
    BattleRunOptions bopt = bopt_in;
    bool anim = false;
    if (const size_t plus = bopt.mode.find("+anim"); plus != std::string::npos) {
        anim = true;
        bopt.mode = bopt.mode.substr(0, plus);
    }
#ifndef ALAMO_SIM_HAVE_ANIM
    if (anim) {
        std::fprintf(stderr, "--battles %s: this build has no engine/anim\n", bopt_in.mode.c_str());
        return 2;
    }
#endif
    std::unique_ptr<FileProvider> files;
    const vfs::Vfs* vfs_files = nullptr;  // = files when it is a VFS (map listing)
    std::string err;
    if (!data_dir.empty()) {
        files = std::make_unique<DirectoryProvider>(data_dir);
    } else {
        IssueSink issues;  // the VFS findings (nothing reads them here yet)
        game::OpenedGameData opened = game::open_game_data(opt.game_dir, opt.game_args, issues);  // ref4 t05
        if (opened.status == game::OpenedGameData::Status::NoData) {
            std::fprintf(stderr, "--battles needs --game <corruption dir>, --data <dir> or ALAMO_FOC_DATA\n");
            return 2;
        }
        if (!opened.ok()) {  // the VFS error or the D1 base-EaW refusal
            std::fprintf(stderr, "%s\n", opened.error.c_str());
            return 2;
        }
        std::unique_ptr<vfs::ModEnvironment> env = std::move(opened.env);
        vfs_files = &env->vfs();
        files = std::move(env);
    }
    std::vector<std::string> diag;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    galactic::GalacticRules rules;
    galactic::ConflictRules crules;
    std::unique_ptr<sim::BattleCatalog> catalog_holder;
    std::vector<std::string> cdiag, catalog_diag;  // the conflict rules' (printed when incomplete), the catalog's
    const sim::SessionDataResult loaded = sim::load_session_data(
        *files, {&db, &raw, &types, &rules, &crules, &catalog_holder},
        [&](const char* step_name, const std::function<bool(std::vector<std::string>&)>& step) {
            const std::string_view n(step_name);
            return step(n == "conflict rules" ? cdiag : n == "battle catalog" ? catalog_diag : diag);
        });
    if (!loaded.ok()) {
        std::fprintf(stderr, "battles: game data incomplete (%zu diagnostics)\n", diag.size());
        return 2;
    }
    if (!loaded.conflict_rules)
        for (const auto& d : cdiag) std::fprintf(stderr, "  %s\n", d.c_str());
    const sim::BattleCatalog& catalog = *catalog_holder;
    const std::string name = !opt.map.empty() ? opt.map : (db.campaigns().empty() ? std::string() : db.campaigns().front().name);
    const galactic::GalacticSetup setup = galactic::build_campaign_setup(db, rules, name, {}, &diag);
    if (setup.map.planets.size() == 0) {
        std::fprintf(stderr, "battles: campaign '%s' has no planets\n", name.c_str());
        return 2;
    }
    std::printf("battles: campaign %s, mode %s, contrast rows %zu, hardpoint records %zu, priority sets %zu, aggressor %u\n",
                name.c_str(), bopt_in.mode.c_str(), crules.contrast.size(), catalog.hardpoint_records(), catalog.priority_sets().size(),
                bopt.aggressor_period);
    struct Out {
        CrcLog crc;
        std::string text;
    };
    auto run_one = [&](int32_t workers, Out& out, bool print) -> bool {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        sim::SimConfig cfg;
        cfg.seed = opt.seed;
        cfg.players = sim::session_players(setup.players.size());
        // The session (sim::assemble_session): host, galaxy, animation, battles glue; no story, scoring or galactic AI.
        sim::SessionOptions so;
        so.config = cfg;
        sim::CampaignBattleOptions& bo = so.battle;
        bo.conflict.human_choice = bopt.mode == "auto" ? galactic::BattleChoice::AutoResolve : galactic::BattleChoice::Fight;
        bo.conflict.fight_ai_battles = bopt.mode == "fight-all";
        bo.tactical = bopt.mode != "auto";
        bo.battle.retreat_ratio = bopt.retreat_ratio;
        bo.battle.max_frames = bopt.max_frames;
        bo.battle.settings = opt.flags.battle;  // #1515
        so.map_loader = sim::CampaignBattles::file_map_loader(*files);
#ifdef ALAMO_SIM_HAVE_ANIM
        so.animation = anim;
        so.animation_crc = true;
#endif
        sim::SessionHooks hooks;
        hooks.after_galactic = [](sim::SimHost&, galactic::GalacticSim& g) {
            g.set_emit_events(true);
            return true;
        };
        hooks.battle_options = [&](sim::SimHost&, galactic::GalacticSim&, sim::CampaignBattleOptions& b) {
            sim::load_tactical_systems(*files, rules, &db.constants(), b, alamo::headless::clash_speech_frames(*files));  // Int-final: weather, retreat, strikes data
            if (vfs_files) {
                // the random map picker's candidate table (CU8F_T03_T05_RE §1.1), built on the first pick [port].
                b.map_candidate_source = sim::map_candidate_source(*files, [v = vfs_files](std::string_view g, bool mod) {
                    return v->list(g, mod ? vfs::Vfs::kLayerMod : vfs::Vfs::kLayerBase | vfs::Vfs::kLayerMeg);
                });
            }
            return true;
        };
        std::unique_ptr<sim::SimHost> host_holder;
#ifdef ALAMO_SIM_HAVE_ANIM
        std::unique_ptr<sim::SimAnimation> animation;  // before the battles glue that points at it
#endif
        std::unique_ptr<sim::CampaignBattles> battles_holder;
        sim::SessionParts parts;
        parts.host = &host_holder;
        parts.battles = &battles_holder;
#ifdef ALAMO_SIM_HAVE_ANIM
        parts.animation = &animation;
#endif
        sim::SessionInputs in;
        in.types = &types;
        in.js = &js;
        in.rules = &rules;
        in.setup = &setup;
        in.crules = &crules;
        in.catalog = &catalog;
        in.files = files.get();
        std::vector<std::string> sdiag;
        const sim::SessionResult sr = sim::assemble_session(parts, in, so, hooks, &sdiag);
        if (!sr.ok()) return false;
        sim::SimHost& host = *host_holder;
        sim::CampaignBattles& battles = *battles_holder;
        galactic::GalacticSim* gs = sr.gs;
        if (bopt.aggressor_period > 0)
            for (uint32_t p = 0; p < host.players() && p < gs->players().size(); ++p)
                host.set_controller(static_cast<uint8_t>(p), sim::CampaignAggressor{bopt.aggressor_period});
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<galactic::GalacticEvent> events;
        uint64_t n = 0;
        while (n < opt.ticks && host.tick_once()) {
            ++n;
            gs->drain_events(events);
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        out.crc = host.crc_log();
        std::string& t = out.text;
        for (const auto& e : battles.conflicts().log()) t += "conflict " + e.text(*gs) + "\n";
        for (const auto& b : battles.log()) t += "battle " + b + "\n";
        uint32_t won = 0, lost = 0, retreat = 0;
        for (const auto& e : events) {
            won += e.kind == galactic::GalacticEventKind::BattleWon;
            lost += e.kind == galactic::GalacticEventKind::BattleLost;
            retreat += e.kind == galactic::GalacticEventKind::BattleRetreat;
        }
        char line[512];
        std::snprintf(line, sizeof line,
                      "campaign %s workers %d: %" PRIu64 " ticks (%.1f ms), galactic frame %d, conflicts %zu (queued now %zu space / %zu land), "
                      "tactical battles %u, story events won %u lost %u retreat %u, final CRC %016" PRIx64 "\n",
                      name.c_str(), workers, n, ms, gs->frame(), battles.conflicts().log().size(),
                      battles.conflicts().space_queue().size(), battles.conflicts().land_queue().size(), battles.battles_fought(), won,
                      lost, retreat, out.crc.records.empty() ? 0 : out.crc.records.back().combined);
        if (print && bopt.verbose) std::printf("%s", t.c_str());
        std::printf("%s", line);
        return true;
    };
    const int32_t w0 = opt.check_workers ? jobs::determinism_worker_counts().front() : opt.workers;
    Out first;
    if (!run_one(w0, first, true)) {
        std::fprintf(stderr, "battles: campaign start failed\n");
        return 1;
    }
    bool ok = true;
    if (opt.check_workers) {
        ok = jobs::check_worker_counts(
            first,
            [&](int32_t w) {
                Out o;
                run_one(w, o, false);
                return o;
            },
            [](const Out& o) -> const CrcLog& { return o.crc; },
            [&](int32_t w, const Out& o, const CrcDivergence& d) {
                std::printf("  workers %d vs %d: CRC %s, conflict/battle log %s\n", w0, w, d.message.c_str(),
                            o.text == first.text ? "identical" : "DIFFERS");
                return o.text == first.text;
            });
    }
    first.crc.comments = {"battles campaign " + name + " mode " + bopt.mode + " seed " + std::to_string(opt.seed) + " ticks " +
                          std::to_string(opt.ticks) + " aggressor " + std::to_string(bopt.aggressor_period)};
    if (!opt.crc_out.empty() && alamo_headless::save_crc_log(first.crc, opt.crc_out, &err)) std::printf("wrote %s\n", opt.crc_out.c_str());
    if (!opt.golden.empty() && alamo_headless::compare_golden(opt.golden, first.crc, ok) != 0) return 2;
    std::printf(ok ? "battles run: OK\n" : "battles run: FAILED\n");
    return ok ? 0 : 1;
}

#else

int battle_run(const MapRunOptions&, const std::string&, const BattleRunOptions&) {
    std::fprintf(stderr, "--battles: this build has no tactical movement/combat modules\n");
    return 2;
}

#endif
