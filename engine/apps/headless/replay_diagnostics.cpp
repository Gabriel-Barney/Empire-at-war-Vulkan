#include "replay_diagnostics.hpp"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <filesystem>

#include "alamo/core/bytes.hpp"
#include "alamo/core/crc_dump.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/sim/sim_host.hpp"

namespace {
using namespace alamo;

// The synthetic fixture changes a live object after the checkpoint, before the next tick's capture.
void inject_health(sim::SimHost& host) {
    auto& store = host.modes().top()->primary();
    for (const auto object : store.all_objects()) {
        if (store.alive(object) && !(store.flags(object) & objects::kFlagMapDecoration)) {
            store.set_health(object, store.health(object) + 1.0f);
            break;
        }
    }
}

bool diagnose(const SaveRunOptions& opt, const StartSession& start, std::string& err) {
    auto run = [&](bool right, uint64_t ticks) -> std::unique_ptr<LoadedSession> {
        auto s = start(right, err);
        if (!s) return nullptr;
        s->host().capture_crc_now();
        if (right && opt.diagnostics.inject_health && ticks) inject_health(s->host());
        for (uint64_t i = 0; i < ticks; ++i)
            if (!s->tick(err)) return nullptr;
        if (s->replay_failures()) {
            err = "recorded commands failed to insert";
            return nullptr;
        }
        return s;
    };
    CrcLog logs[2];
    for (int side = 0; side < 2; ++side) {
        auto s = run(side != 0, opt.ticks);
        if (!s) return false;
        logs[side] = s->crc_log();
    }
    const auto diff = first_divergence(logs[0], logs[1]);
    if (!diff.diverged) {
        std::puts("divergence: CRCs match");
        return true;
    }
    std::puts(diff.message.c_str());
    if (diff.system.empty() || diff.system == "parity") {
        err = "no dump yet for this difference";
        return false;
    }
    CrcDump dumps[2];
    for (int side = 0; side < 2; ++side) {
        const auto& log = logs[side];
        const auto system = std::find(log.systems.begin(), log.systems.end(), diff.system);
        if (system == log.systems.end()) {
            err = "no dump yet for " + diff.system;
            return false;
        }
        const auto index = static_cast<size_t>(system - log.systems.begin());
        const auto record = std::ranges::lower_bound(log.records, diff.tick, {}, &CrcRecord::tick);
        if (record == log.records.end() || record->tick != diff.tick) {
            err = "no matching tick to replay";
            return false;
        }
        const auto ticks = diff.tick - log.records.front().tick;
        auto s = run(side != 0, ticks);
        if (!s) return false;
        if (s->frame() != diff.tick || s->crc_log().records.back().systems[index] != record->systems[index]) {
            err = "rerun did not reproduce the original CRC at tick " + std::to_string(diff.tick);
            return false;
        }
        dumps[side] = s->host().crc_registry().dump_system(diff.system);
    }
    const auto report = compare_dumps(dumps[0], dumps[1]);
    std::fputs(report.c_str(), stdout);
    const auto& prefix = opt.diagnostics.divergence;
    if (!write_text_file(prefix + ".left.txt", dumps[0].text(), &err) ||
        !write_text_file(prefix + ".right.txt", dumps[1].text(), &err)) return false;
    write_text_file(prefix + ".diff.txt", diff.message + "\n" + report, &err);
    return false;  // A diagnosed divergence still fails a check.
}

}  // namespace

bool valid_diagnostic_paths(const SaveRunOptions& opt) {
    auto separate = [&](const std::string& output) {
        const auto destination = long_path(path_from_host_string(output));
        for (const auto* path : {&opt.load_file, &opt.save_file, &opt.replay, &opt.crc_out, &opt.record_orders}) {
            if (path->empty()) continue;
            std::error_code ec;
            // equivalent catches hard links, but needs both files to exist.
            const auto other = long_path(path_from_host_string(*path));
            if (_wcsicmp(other.c_str(), destination.c_str()) == 0 || std::filesystem::equivalent(other, destination, ec)) {
                log::errorf("replay", "choose a separate diagnostic output file for %s", output.c_str());
                return false;
            }
        }
        return true;
    };
    if (!opt.diagnostics.visual_log.empty()) return separate(opt.diagnostics.visual_log);
    if (!opt.diagnostics.divergence.empty())
        for (const auto* suffix : {".left.txt", ".right.txt", ".diff.txt"})
            if (!separate(opt.diagnostics.divergence + suffix)) return false;
    return true;
}

visual_log::Settings replay_settings(const BattleFlags& flags) {
    visual_log::Settings s;
#ifdef ALAMO_SIM_HAVE_BATTLES
    s.streams = flags.battle.streams;
    s.space_steering = flags.battle.space_steering;
    s.parallel_combat = flags.battle.parallel_combat;
#endif
    s.amortize_ai = flags.amortize_ai;
    s.ai_lane = flags.ai_lane;
    if (flags.k_ai) s.k_ai = *flags.k_ai;
    return s;
}

int compare_sessions(const SaveRunOptions& opt, const StartSession& start) {
    std::string err;
    if (diagnose(opt, start, err)) return 0;
    if (!err.empty()) alamo::log::errorf("divergence", "%s", err.c_str());
    return 1;
}
