// alamo_headless --map: loads the game's object types and a .ted map through the VFS, spawns the
// map into a tactical mode and runs the G0 host (engine/apps/sim), printing per-tick CRCs.
#include "map_run.hpp"
#include "crc_out.hpp"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>

#include "alamo/commands/recording.hpp"
#include "alamo/core/compat_issue.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/jobs/crc_recorder.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/scenario.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/vfs/mod_environment.hpp"
#include "alamo/game/open_game_data.hpp"  // ref4 t05

namespace {

double ms_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

// ums2 / ref4 t05: the game's files through open_game_data (--game, else ALAMO_FOC_DATA). nullptr after printing `usage`
// (no folder), the VFS error or the D1 base-EaW refusal to stderr.
std::unique_ptr<alamo::vfs::ModEnvironment> open_game(const std::string& game_dir, const std::vector<std::string>& args, const char* usage) {
    alamo::IssueSink issues;  // the VFS findings (nothing reads them here yet)
    alamo::game::OpenedGameData opened = alamo::game::open_game_data(game_dir, args, issues);
    if (opened.status == alamo::game::OpenedGameData::Status::NoData) {
        std::fprintf(stderr, "%s\n", usage);
        return nullptr;
    }
    if (!opened.ok()) {
        std::fprintf(stderr, "%s\n", opened.error.c_str());
        return nullptr;
    }
    return std::move(opened.env);
}

}  // namespace

std::unique_ptr<alamo::FileProvider> open_folder_files(const std::string& root, const std::vector<std::string>& args,
                                                       std::vector<std::string>& diag) {
    if (args.empty()) return std::make_unique<alamo::DirectoryProvider>(root);
    alamo::IssueSink issues;
    alamo::game::OpenedGameData opened = alamo::game::open_game_data(root, args, issues, {.eaw_root = std::string()});
    if (opened.ok()) return std::move(opened.env);
    diag.push_back(opened.error);
    return nullptr;
}

int economy_run(const MapRunOptions& opt, const std::string& data_dir) {
    using namespace alamo;
    std::unique_ptr<FileProvider> files;
    std::string err;
    if (!data_dir.empty()) {
        files = std::make_unique<DirectoryProvider>(data_dir);
    } else {
        files = open_game(opt.game_dir, opt.game_args, "--economy needs --game <corruption dir>, --data <dir> or ALAMO_FOC_DATA");
        if (!files) return 2;
    }
    std::vector<std::string> diag;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    galactic::GalacticRules rules;
    if (!db.load(*files, {}, &diag) || !raw.load(*files, &diag) || !types.build(raw, files.get(), &diag) ||
        !galactic::load_galactic_rules(*files, db, types, rules, &diag)) {
        std::fprintf(stderr, "economy: game data incomplete (%zu diagnostics)\n", diag.size());
        return 2;
    }
    const std::string name = !opt.map.empty() ? opt.map : (db.campaigns().empty() ? std::string() : db.campaigns().front().name);
    const galactic::GalacticSetup setup = galactic::build_campaign_setup(db, rules, name, {}, &diag);
    if (setup.map.planets.size() == 0) {
        std::fprintf(stderr, "economy: campaign '%s' has no planets\n", name.c_str());
        return 2;
    }
    auto run_one = [&](int32_t workers, CrcLog& log) -> bool {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        sim::SimConfig cfg;
        cfg.seed = opt.seed;
        cfg.players = sim::session_players(setup.players.size());
        sim::SimHost host(types, js, cfg);
        galactic::GalacticSim* gs = host.start_galactic(rules, setup);
        if (!gs) return false;
        const auto t0 = std::chrono::steady_clock::now();
        const uint64_t n = host.run_fast(opt.ticks);
        log = host.crc_log();
        std::printf("campaign %s workers %d: %" PRIu64 " ticks (%.1f ms), galactic frame %d, fiscal cycles %d, planets %zu, "
                    "fleets %zu, objects %zu, credits:",
                    name.c_str(), workers, n, ms_since(t0), gs->frame(), gs->galactic_day(), gs->planets().size(),
                    gs->fleets().size(), gs->store().live_count());
        for (size_t p = 0; p < gs->players().size(); ++p)
            std::printf(" %zu=%.0f/%d", p, static_cast<double>(gs->credits(static_cast<int32_t>(p))),
                        gs->planets_owned(static_cast<int32_t>(p)));
        std::printf(", final CRC %016" PRIx64 " parity %08x\n", log.records.empty() ? 0 : log.records.back().combined,
                    log.records.empty() ? 0u : log.records.back().parity);
        return true;
    };
    CrcLog first;
    if (!run_one(opt.check_workers ? jobs::determinism_worker_counts().front() : opt.workers, first)) {
        std::fprintf(stderr, "economy: GalacticSim::start failed\n");
        return 1;
    }
    bool ok = true;
    if (opt.check_workers) {
        const int32_t w0 = jobs::determinism_worker_counts().front();
        ok = jobs::check_worker_counts(
            first,
            [&](int32_t w) {
                CrcLog other;
                run_one(w, other);
                return other;
            },
            [](const CrcLog& l) -> const CrcLog& { return l; },
            [&](int32_t w, const CrcLog&, const CrcDivergence& d) {
                std::printf("  workers %d vs %d: %s\n", w0, w, d.message.c_str());
                return true;
            });
    }
    first.comments = {"economy campaign " + name + " seed " + std::to_string(opt.seed) + " ticks " + std::to_string(opt.ticks)};
    if (!opt.crc_out.empty() && alamo_headless::save_crc_log(first, opt.crc_out, &err)) std::printf("wrote %s\n", opt.crc_out.c_str());
    if (!opt.golden.empty() && alamo_headless::compare_golden(opt.golden, first, ok) != 0) return 2;
    std::printf(ok ? "economy run: OK\n" : "economy run: FAILED\n");
    return ok ? 0 : 1;
}

int story_run(const MapRunOptions& opt, const std::string& data_dir, const std::string& story_out,
              const std::string& story_golden) {
    using namespace alamo;
    if (!sim::SimHost::story_supported()) {
        std::fprintf(stderr, "--story: this build has no engine/lua\n");
        return 2;
    }
    std::unique_ptr<FileProvider> files;
    std::string err;
    if (!data_dir.empty()) {
        files = std::make_unique<DirectoryProvider>(data_dir);
    } else {
        files = open_game(opt.game_dir, opt.game_args, "--story needs --game <corruption dir>, --data <dir> or ALAMO_FOC_DATA");
        if (!files) return 2;
    }
    std::vector<std::string> diag;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    galactic::GalacticRules rules;
    if (!db.load(*files, {}, &diag) || !raw.load(*files, &diag) || !types.build(raw, files.get(), &diag) ||
        !galactic::load_galactic_rules(*files, db, types, rules, &diag)) {
        std::fprintf(stderr, "story: game data incomplete (%zu diagnostics)\n", diag.size());
        return 2;
    }
    // [name-ok: test host default campaign (--story without --map)]
    const std::string name = !opt.map.empty() ? opt.map : std::string("Full_Story_Campaign_Underworld");
    const data::CampaignDef* camp = nullptr;
    for (const auto& c : db.campaigns())
        if (c.name == name) camp = &c;
    if (!camp) {
        std::fprintf(stderr, "story: campaign '%s' not found\n", name.c_str());
        return 2;
    }
    const galactic::GalacticSetup setup = galactic::build_campaign_setup(db, rules, name, {}, &diag);
    const std::string header = "story campaign " + name + " seed " + std::to_string(opt.seed) + " ticks " + std::to_string(opt.ticks);
    auto run_one = [&](int32_t workers, std::string& log, CrcLog& crc) -> bool {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        sim::SimConfig cfg;
        cfg.seed = opt.seed;
        cfg.story_crc = true;
        cfg.players = sim::session_players(setup.players.size());
        sim::SimHost host(types, js, cfg);
        if (opt.scoring)  // q6 t06
            if (const auto scoring = db.constants().get("Game_Scoring_Script_Name"))
                host.set_scoring_script(files.get(), std::string(*scoring));
        host.set_scoring_campaign(name);  // Game_Mode_Starting_Event("Galactic", campaign)
        galactic::GalacticSim* gs = host.start_galactic(rules, setup);
        if (!gs) return false;
        sim::StoryStart st;
        st.files = files.get();
        st.plot_sets = sim::campaign_plot_sets(*camp, *gs);
        std::vector<std::string> sd;
        const bool started = host.start_story(st, &sd);
        if (!started || host.story()->plot_set_count() < st.plot_sets.size())  // #1884: a dropped plot set too
            for (const auto& d : sd) std::fprintf(stderr, "%s\n", d.c_str());
        if (!started) return false;
        const auto t0 = std::chrono::steady_clock::now();
        const uint64_t n = host.run_fast(opt.ticks);
        const sim::StorySession& s = *host.story();
        log = s.log_text(header);
        crc = host.crc_log();
        std::printf("story %s workers %d: %" PRIu64 " ticks (%.1f ms), %zu plot sets, %zu scripts, %zu triggers, %zu story events "
                    "fired, %zu Lua messages, final CRC %016" PRIx64 "\n",
                    name.c_str(), workers, n, ms_since(t0), s.plot_set_count(), s.script_count(), s.triggers().size(),
                    s.log().size(), s.lua_messages().size(), crc.records.empty() ? 0 : crc.records.back().combined);
        if (!opt.quiet && workers == (opt.check_workers ? jobs::determinism_worker_counts().front() : opt.workers)) {
            for (const auto& e : s.log()) std::printf("  %s\n", e.text().c_str());
            for (const auto& m : s.lua_messages()) std::printf("  lua: %s\n", m.c_str());
            for (const auto& m : host.scoring_messages()) std::printf("  scoring: %s\n", m.c_str());
            if (opt.scoring)  // q6 t09
                std::printf("  scoring: %" PRIu64 " services, %" PRIu64 " event calls, %" PRIu64 " releases, script %s\n",
                            host.scoring_services(), host.scoring_calls(), host.scoring_releases(),
                            host.scoring_vm() ? "running" : "gone");
        }
        return true;
    };
    std::string log;
    CrcLog crc;
    if (!run_one(opt.check_workers ? jobs::determinism_worker_counts().front() : opt.workers, log, crc)) {
        std::fprintf(stderr, "story: campaign start failed\n");
        return 1;
    }
    bool ok = true;
    if (opt.check_workers) {
        struct StoryOut {
            std::string text;
            CrcLog crc_log;
        };
        const int32_t w0 = jobs::determinism_worker_counts().front();
        ok = jobs::check_worker_counts(
            StoryOut{log, crc},
            [&](int32_t w) {
                StoryOut o;
                run_one(w, o.text, o.crc_log);
                return o;
            },
            [](const StoryOut& o) -> const CrcLog& { return o.crc_log; },
            [&](int32_t w, const StoryOut& o, const CrcDivergence& d) {
                std::printf("  workers %d vs %d: CRC %s, story log %s\n", w0, w, d.message.c_str(),
                            o.text == log ? "identical" : "DIFFERS");
                return o.text == log;
            });
    }
    crc.comments = {header};
    if (!story_out.empty()) {
        std::ofstream(alamo::path_from_utf8(story_out), std::ios::binary) << log;
        std::printf("wrote %s\n", story_out.c_str());
    }
    if (!opt.crc_out.empty() && alamo_headless::save_crc_log(crc, opt.crc_out, &err)) std::printf("wrote %s\n", opt.crc_out.c_str());
    if (!story_golden.empty()) {
        std::ifstream in(alamo::path_from_utf8(story_golden), std::ios::binary);
        std::string want((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        want.erase(std::remove(want.begin(), want.end(), '\r'), want.end());
        // '#' header lines (run description) are not compared.
        auto body = [](const std::string& s) {
            std::string out;
            size_t i = 0;
            while (i < s.size()) {
                const size_t e = std::min(s.find('\n', i), s.size());
                if (s[i] != '#') out.append(s, i, e - i).push_back('\n');
                i = e + 1;
            }
            return out;
        };
        const bool same = !want.empty() && body(want) == body(log);
        std::printf("story golden %s: %s\n", story_golden.c_str(), same ? "MATCH" : "DIFFERS");
        if (!same) ok = false;
    }
    if (!opt.golden.empty() && alamo_headless::compare_golden(opt.golden, crc, ok) != 0) return 2;
    std::printf(ok ? "story run: OK\n" : "story run: FAILED\n");
    return ok ? 0 : 1;
}

int map_run(const MapRunOptions& opt) {
    using namespace alamo;
    const std::string root = alamo::game::game_data_root(opt.game_dir);
    std::string err;
    const auto files = open_game(opt.game_dir, opt.game_args, "--map needs --game <corruption dir> or ALAMO_FOC_DATA");
    if (!files) return 2;
    auto t0 = std::chrono::steady_clock::now();
    objects::ObjectTypeDatabase db;
    if (!db.load(*files)) {
        std::fprintf(stderr, "GameObjectFiles.xml not found under %s\n", root.c_str());
        return 2;
    }
    objects::GameObjectTypes types;
    types.build(db, files.get());
    const sim::TypeCrcIndex index(types);
    std::printf("types: %zu definitions (%zu names) in %.0f ms\n", types.size(), index.size(), ms_since(t0));
    terrain::MapData map;
    if (!terrain::load_map(*files, opt.map, map, &err)) {
        std::fprintf(stderr, "map %s: %s\n", opt.map.c_str(), err.c_str());
        return 2;
    }

    commands::CommandRecording replay;
    if (!opt.replay.empty() && !commands::CommandRecording::load(opt.replay, replay, &err)) {
        std::fprintf(stderr, "replay: %s\n", err.c_str());
        return 2;
    }
    sim::MapRunSpec spec;
    spec.ticks = opt.ticks;
    if (!opt.replay.empty() && !opt.ticks_set && replay.end_tick > 1) spec.ticks = replay.end_tick - 1;
    spec.seed = opt.seed;
    spec.ai = opt.ai;
    spec.realtime = opt.realtime;
    spec.replay = opt.replay.empty() ? nullptr : &replay;

    auto print_run = [&](const sim::MapRunResult& r, int32_t w, bool ticks) {
        if (ticks && !opt.quiet)
            for (const CrcRecord& c : r.log.records)
                std::printf("tick %5" PRIu64 "  crc %016" PRIx64 "  parity %08x\n", c.tick, c.combined, c.parity);
        const uint64_t fin = r.log.records.empty() ? 0 : r.log.records.back().combined;
        const uint32_t par = r.log.records.empty() ? 0 : r.log.records.back().parity;
        std::printf("map %s workers %d: %" PRIu64 " ticks (%.1f ms, %.0f ticks/s), commands applied %" PRIu64
                    " rejected %" PRIu64 ", live objects %u, orders pending %u, final CRC %016" PRIx64 " parity %08x\n",
                    opt.map.c_str(), w, r.ticks, r.run_ms, r.run_ms > 0 ? static_cast<double>(r.ticks) * 1000.0 / r.run_ms : 0.0,
                    r.applied, r.rejected, r.live_objects, r.orders_pending, fin, par);
    };

    commands::CommandRecording rec;
    spec.record = opt.record_orders.empty() ? nullptr : &rec;
    spec.workers = opt.check_workers ? alamo::jobs::determinism_worker_counts().front() : opt.workers;
    sim::MapRunResult first = sim::run_map(types, map, index, spec);
    const sim::SpawnReport& s = first.spawn;
    std::printf("%s map %s: %u placements, %u spawned (%u units, %u structures, %u props), %u unknown types, "
                "%u in spatial trees, owners:", map.is_space() ? "space" : "land", opt.map.c_str(), s.placements,
                s.spawned, s.units, s.structures, s.props, s.unknown_type, s.in_trees);
    for (const auto& [o, n] : s.per_owner) std::printf(" %d=%u", o, n);
    std::printf("\n");
    print_run(first, spec.workers, true);

    bool ok = true;
    if (opt.check_workers) {
        ok = alamo::jobs::check_worker_counts(
            first,
            [&](int32_t w) {
                sim::MapRunSpec o = spec;
                o.workers = w;
                o.record = nullptr;
                return sim::run_map(types, map, index, o);
            },
            [](const sim::MapRunResult& r) -> const CrcLog& { return r.log; },
            [&](int32_t w, const sim::MapRunResult& r, const CrcDivergence& d) {
                print_run(r, w, false);
                std::printf("  workers %d vs %d: %s\n", spec.workers, w, d.message.c_str());
                return true;
            });
    }
    first.log.comments = {"map " + opt.map + " seed " + std::to_string(opt.replay.empty() ? opt.seed : replay.seed) +
                          " ticks " + std::to_string(first.ticks) +
                          (opt.replay.empty() ? std::string(" live orders")
                                              : " replay " + alamo::path_to_utf8(alamo::path_from_host_string(opt.replay).filename())),
                          "spawned " + std::to_string(s.spawned) + " commands applied " + std::to_string(first.applied) +
                              " rejected " + std::to_string(first.rejected)};
    if (!opt.record_orders.empty()) {
        rec.meta = {{"map", opt.map}};
        if (!rec.save(opt.record_orders, &err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 2;
        }
        std::printf("wrote %s: %zu commands in %zu batches\n", opt.record_orders.c_str(), rec.command_count(),
                    rec.batches.size());
    }
    if (!opt.crc_out.empty()) {
        if (!alamo_headless::save_crc_log(first.log, opt.crc_out, &err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 2;
        }
        std::printf("wrote %s (%zu records)\n", opt.crc_out.c_str(), first.log.records.size());
    }
    if (!opt.golden.empty() && alamo_headless::compare_golden(opt.golden, first.log, ok, true) != 0) return 2;
    std::printf(ok ? "map run: OK\n" : "map run: FAILED\n");
    return ok ? 0 : 1;
}
