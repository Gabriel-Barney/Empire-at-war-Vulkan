// #160: the in-game benchmark screen, its render-free half (alamo_game_core; the exe side is app/app_bench_menu.cpp, the
// dialog is ui IDD_PORT_BENCH_DIALOG). A menu run is a child process: `alamo_game --game <root> --bench-scenario <scene>
// --bench-report <file>` (the base game, no mod arguments), so the benchmark's window size, present mode, audio backend
// and CRC cadence stay whole-process settings and the player's options and saves are never touched (a benchmark run
// writes no options file). Escape in the child cancels the run (result "cancelled", exit kBenchExitCancelled).
//
//   SCENES   the committed rendered scenes (tests/benchmark/*.abench with `host game`) as each build makes them
//            (build/bench_scenarios, CTest fixtures alamo_bench_scenario_<scene>, tools/goldens/bench_scenarios.py). The
//            folder is <exe>/../bench_scenarios unless --bench-scenes DIR names another. A scene that is missing, not
//            complete or not a game scene is listed with why and the command that makes it; one that is stale for this
//            build only shows at run time (exit 3).
//   REPORTS  %LOCALAPPDATA%\alamo\Benchmarks\<scene>-<yyyymmdd-hhmmss>.json.
//   RESULTS  bench_outcome (the child's exit code) and bench_result_lines (the report read back) give the results list.
#pragma once
#include <cstdint>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace alamo::game {

// The exit code of a cancelled benchmark run (0 ok, 1 failed, 3 scenario changed: app_benchmark.cpp bench_finish).
inline constexpr int kBenchExitCancelled = 4;
// What makes the scenes (with ALAMO_FOC_DATA set): shown with a missing or stale scene.
inline constexpr std::string_view kBenchSceneMakeCommand = "dev.cmd test -R ^alamo_bench_scenario_";

// The scenes the menu offers, in menu order (the rendered scenes engine/apps/game/CMakeLists.txt runs).
std::span<const std::string_view> bench_menu_scene_names();

struct BenchMenuScene {
    std::string name{};   // the recipe stem (space_battle_game)
    std::string path{};   // <dir>/<name>.abench, UTF-8
    uint64_t ticks = 0;   // measured ticks (30 per game second); 0 when the scene does not load
    std::string problem{};  // "" = runnable; else why not ("not made yet", "incomplete: ...", ...)
    bool runnable() const { return problem.empty(); }
};
// The scenes folder: `override_dir` when given, else <folder of exe_path>/../bench_scenarios (UTF-8, normalized).
std::string bench_scenes_dir(std::string_view exe_path, std::string_view override_dir);
// Every menu scene in `dir`, each checked (Scenario::load, host game, verify_files).
std::vector<BenchMenuScene> list_bench_menu_scenes(const std::string& dir);
// The list row: "Space battle game  (30 s)", or "... (not made)" / "(not usable)" for a scene with a problem.
std::string bench_scene_label(const BenchMenuScene& s);
// The lines the results list shows for a scene that cannot run: why, then bench_make_lines of its folder.
std::vector<std::string> bench_scene_problem_lines(const BenchMenuScene& s, const std::string& dir);
// Where the scenes are looked for and how to make them, one short line each (the results list does not wrap).
std::vector<std::string> bench_make_lines(const std::string& dir);

// <reports_dir>/<scene>-<yyyymmdd-hhmmss>.json for a run started at `local` (local time).
std::string bench_report_path(const std::string& reports_dir, std::string_view scene, const std::tm& local);
// The child's arguments (argv[1..]): --game <root> (when known) --bench-scenario <scene> --bench-report <report>.
std::vector<std::string> bench_child_args(const std::string& game_root, const std::string& scene_path, const std::string& report);

enum class BenchOutcome : uint8_t { Ok, Failed, Changed, Cancelled, Crashed };
BenchOutcome bench_outcome(int exit_code);  // 0 / 1 / 3 / kBenchExitCancelled; anything else = Crashed
const char* bench_outcome_name(BenchOutcome o);  // "ok" / "failed" / "scenario changed" / "cancelled" / "did not finish"

// The results lines of one scene run: "<label>: <outcome>[ - error]", then (a report with measured frames) the frame
// times "median / p99 / worst" in ms, the device, resolution and preset, and the report's file name (the caller names
// the folder once). A run that wrote no readable report says so. `report_json` is the report file's text ("" = none).
std::vector<std::string> bench_result_lines(std::string_view scene, BenchOutcome outcome, std::string_view report_json,
                                            std::string_view report_path);

}  // namespace alamo::game
