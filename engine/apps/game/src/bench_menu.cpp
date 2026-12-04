// #160: the benchmark screen's render-free half (bench_menu.hpp).
#include "alamo/game/bench_menu.hpp"

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <system_error>

#include "alamo/game/host_text.hpp"
#include "alamo/sim/bench_json.hpp"
#include "alamo/sim/bench_scenario.hpp"

namespace alamo::game {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kSceneNames[] = {"space_battle_game", "nebula_battle", "water_battle"};

// "space_battle_game" -> "Space battle game"
std::string pretty_name(std::string_view stem) {
    std::string s(stem);
    for (char& c : s)
        if (c == '_') c = ' ';
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

std::string fixed(double v, int places) {
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", places, v);
    return b;
}

}  // namespace

std::span<const std::string_view> bench_menu_scene_names() { return kSceneNames; }

std::string bench_scenes_dir(std::string_view exe_path, std::string_view override_dir) {
    if (!override_dir.empty()) return host_utf8(host_path(override_dir).lexically_normal());
    const fs::path exe = host_path(exe_path);
    return host_utf8((exe.parent_path().parent_path() / "bench_scenarios").lexically_normal());
}

std::vector<BenchMenuScene> list_bench_menu_scenes(const std::string& dir) {
    std::vector<BenchMenuScene> out;
    for (const std::string_view name : kSceneNames) {
        BenchMenuScene s;
        s.name = std::string(name);
        const fs::path p = host_path(dir) / (s.name + ".abench");
        s.path = host_utf8(p);
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) {
            s.problem = "not made yet";
            out.push_back(std::move(s));
            continue;
        }
        sim::bench::Scenario sc;
        std::string err;
        if (!sim::bench::Scenario::load(s.path, sc, &err)) {
            s.problem = "does not load: " + err;
        } else if (sc.host != sim::bench::Host::Game) {
            s.problem = "not a rendered scene (host " + std::string(sim::bench::host_name(sc.host)) + ")";
        } else {
            s.ticks = sc.ticks;
            if (!sim::bench::verify_files(sc, &err)) s.problem = "incomplete: " + err;
        }
        out.push_back(std::move(s));
    }
    return out;
}

std::string bench_scene_label(const BenchMenuScene& s) {
    std::string l = pretty_name(s.name);
    if (s.problem.empty()) {
        const uint64_t secs = (s.ticks + 15) / 30;  // 30 ticks per game second
        l += "  (" + std::to_string(secs) + " s)";
    } else {
        l += s.problem.rfind("not made", 0) == 0 ? "  (not made)" : "  (not usable)";
    }
    return l;
}

std::vector<std::string> bench_scene_problem_lines(const BenchMenuScene& s, const std::string& dir) {
    std::vector<std::string> lines = {pretty_name(s.name) + ": cannot run", "  " + s.problem};
    for (std::string& l : bench_make_lines(dir)) lines.push_back(std::move(l));
    return lines;
}

std::vector<std::string> bench_make_lines(const std::string& dir) {
    return {"Scenes folder:", "  " + dir, "Make the scenes with:", "  " + std::string(kBenchSceneMakeCommand), "  (ALAMO_FOC_DATA set)"};
}

std::string bench_report_path(const std::string& reports_dir, std::string_view scene, const std::tm& local) {
    char stamp[32];
    std::snprintf(stamp, sizeof stamp, "%04d%02d%02d-%02d%02d%02d", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
                  local.tm_min, local.tm_sec);
    return host_utf8(host_path(reports_dir) / (std::string(scene) + "-" + stamp + ".json"));
}

std::vector<std::string> bench_child_args(const std::string& game_root, const std::string& scene_path, const std::string& report) {
    std::vector<std::string> a;
    if (!game_root.empty()) a.insert(a.end(), {"--game", game_root});
    a.insert(a.end(), {"--bench-scenario", scene_path, "--bench-report", report});
    return a;
}

BenchOutcome bench_outcome(int exit_code) {
    switch (exit_code) {
        case 0: return BenchOutcome::Ok;
        case 1: return BenchOutcome::Failed;
        case 3: return BenchOutcome::Changed;
        case kBenchExitCancelled: return BenchOutcome::Cancelled;
        default: return BenchOutcome::Crashed;
    }
}

const char* bench_outcome_name(BenchOutcome o) {
    switch (o) {
        case BenchOutcome::Ok: return "ok";
        case BenchOutcome::Failed: return "failed";
        case BenchOutcome::Changed: return "scenario changed";
        case BenchOutcome::Cancelled: return "cancelled";
        case BenchOutcome::Crashed: return "did not finish";
    }
    return "?";
}

std::vector<std::string> bench_result_lines(std::string_view scene, BenchOutcome outcome, std::string_view report_json,
                                            std::string_view report_path) {
    std::vector<std::string> lines;
    sim::bench::Json j;
    const bool have = !report_json.empty() && sim::bench::Json::parse(report_json, j) && j.find("alamo_game_benchmark");
    std::string head = pretty_name(scene) + ": " + bench_outcome_name(outcome);
    if (have && outcome != BenchOutcome::Ok && outcome != BenchOutcome::Cancelled) {
        if (const sim::bench::Json* e = j.find("error"); e && !e->as_string().empty()) head += " - " + e->as_string();
    }
    lines.push_back(std::move(head));
    if (outcome == BenchOutcome::Changed)
        lines.insert(lines.end(), {"  Stale for this build; remake it with:", "  " + std::string(kBenchSceneMakeCommand)});
    if (!have) {
        lines.push_back(outcome == BenchOutcome::Crashed ? "The run stopped without a report." : "No readable report.");
        return lines;
    }
    const double frames = j.find("frames") ? j.find("frames")->as_number() : 0;
    if (frames > 0) {
        const auto ms = [&](const char* key) {
            const sim::bench::Json* v = j.at(std::string("frame_ms.") + key);
            return fixed(v ? v->as_number() : 0, 2);
        };
        lines.push_back("  Frame time (ms): median " + ms("median") + ", p99 " + ms("p99") + ", worst " + ms("worst"));
        lines.push_back("  " + fixed(frames, 0) + " frames measured");
    }
    const auto str = [&](const char* key) {
        const sim::bench::Json* v = j.find(key);
        return v ? v->as_string() : std::string();
    };
    const auto num = [&](const char* key) {
        const sim::bench::Json* v = j.find(key);
        return v ? fixed(v->as_number(), 0) : std::string("0");
    };
    if (!str("device").empty()) lines.push_back("  Device: " + str("device"));
    lines.push_back("  Resolution: " + num("width") + " x " + num("height") + ", preset " + str("preset"));
    lines.push_back("  Report: " + host_utf8(host_path(report_path).filename()));
    return lines;
}

}  // namespace alamo::game
