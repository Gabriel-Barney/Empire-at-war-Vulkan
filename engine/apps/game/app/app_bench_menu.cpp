// alamo_game App: #160 the benchmark screen (ui IDD_PORT_BENCH_DIALOG, game/bench_menu.hpp has the render-free half).
// Run starts a child alamo_game (bench_child_args: this game folder, the scene, a report under
// %LOCALAPPDATA%\alamo\Benchmarks) for one scene, or for each runnable scene in turn for the full run. While a child
// runs this window is hidden and draws nothing (run() polls the child instead of calling frame()); each finished child's
// report is read back into the results list, and the window comes back once the last one ends. A cancelled scene (Escape
// in the child) ends a full run. The benchmark is a whole-process mode, so this process's settings, options files and
// saves are never touched.
#include <ctime>
#include <filesystem>

#include "game_app.hpp"
#include "game_display.hpp"
#include "alamo/core/bytes.hpp"  // read_text_file

namespace alamo_game_app {
namespace {

constexpr const char* kFullRunId = "full";

std::vector<std::u32string> utf32_lines(const std::vector<std::string>& lines) {
    std::vector<std::u32string> out;
    for (const std::string& l : lines) out.push_back(ui::utf8_to_utf32(l));
    return out;
}

// %LOCALAPPDATA%\alamo\Benchmarks, else the temp folder's alamo_benchmarks.
std::string bench_reports_dir() {
    const std::string la = game::env_utf8("LOCALAPPDATA");
    std::error_code ec;
    const std::filesystem::path dir = !la.empty() ? game::host_path(la) / "alamo" / "Benchmarks"
                                                  : std::filesystem::temp_directory_path(ec) / "alamo_benchmarks";
    return game::host_utf8(dir);
}

}  // namespace

void App::init_bench_menu(ui::MenuProviders& mp) {
    bench_menu_.dir = game::bench_scenes_dir(game::self_exe_path(), opt_.bench_scenes);
    std::printf("benchmark scenes: %s\n", bench_menu_.dir.c_str());
    mp.bench_scenes = [this] {
        const std::vector<game::BenchMenuScene> scenes = game::list_bench_menu_scenes(bench_menu_.dir);
        std::vector<ui::BenchMenuEntry> rows;
        ui::BenchMenuEntry full;
        full.id = kFullRunId;
        uint64_t ticks = 0;
        size_t runnable = 0;
        for (const game::BenchMenuScene& s : scenes)
            if (s.runnable()) ticks += s.ticks, ++runnable;
        full.label = ui::utf8_to_utf32("Full run  (" + std::to_string(runnable) + (runnable == 1 ? " scene, " : " scenes, ") +
                                       std::to_string((ticks + 15) / 30) + " s)");
        full.runnable = runnable > 0;
        if (!full.runnable) {
            full.note.push_back(U"No benchmark scene can run.");
            for (const game::BenchMenuScene& s : scenes) full.note.push_back(ui::utf8_to_utf32("  " + s.name + ": " + s.problem));
            for (const std::u32string& l : utf32_lines(game::bench_make_lines(bench_menu_.dir))) full.note.push_back(l);
        }
        rows.push_back(std::move(full));
        for (const game::BenchMenuScene& s : scenes) {
            ui::BenchMenuEntry e;
            e.id = s.name;
            e.label = ui::utf8_to_utf32(game::bench_scene_label(s));
            e.runnable = s.runnable();
            if (!e.runnable) e.note = utf32_lines(game::bench_scene_problem_lines(s, bench_menu_.dir));
            rows.push_back(std::move(e));
        }
        return rows;
    };
}

void App::run_bench_menu(const std::string& id) {
    if (bench_child_running()) return;
    BenchMenuState& m = bench_menu_;
    m.queue.clear();
    m.lines.clear();
    for (game::BenchMenuScene& s : game::list_bench_menu_scenes(m.dir))
        if (s.runnable() && (id == kFullRunId || s.name == id)) m.queue.push_back(std::move(s));
    if (m.queue.empty()) {  // the scene went away since the dialog opened
        std::vector<std::string> lines = {"Nothing to run: the scene is missing or not usable."};
        for (std::string& l : game::bench_make_lines(m.dir)) lines.push_back(std::move(l));
        ui_.front.set_bench_results(utf32_lines(lines));
        return;
    }
    if (!start_bench_scene()) {
        bench_menu_done();
        return;
    }
    audio_.set_app_active(false);  // the menu's music and sounds hold while the run has the screen
    show_app_window(win_.native_handle(), false);
}

bool App::start_bench_scene() {
    BenchMenuState& m = bench_menu_;
    const game::BenchMenuScene& s = m.queue.front();
    const std::string dir = bench_reports_dir();
    std::error_code ec;
    std::filesystem::create_directories(game::host_path(dir), ec);
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    m.report = game::bench_report_path(dir, s.name, local);
    const std::vector<std::string> args = game::bench_child_args(game_root_, s.path, m.report);
    std::string all;
    for (const std::string& a : args) all += " " + a;
    std::printf("benchmark menu: run:%s\n", all.c_str());
    std::string err;
    m.process = game::start_self(game::windows_command_line(args), &err);
    if (!m.process) {
        m.lines.push_back(s.name + ": could not start - " + err);
        m.queue.clear();
        return false;
    }
    return true;
}

void App::poll_bench_menu() {
    BenchMenuState& m = bench_menu_;
    int code = 0;
    if (!m.process || !game::child_finished(m.process, code)) return;
    const game::BenchMenuScene s = m.queue.front();
    m.queue.erase(m.queue.begin());
    const game::BenchOutcome outcome = game::bench_outcome(code);
    std::string json;
    if (!read_text_file(m.report, json)) json.clear();
    std::printf("benchmark menu: %s %s (exit %d)\n", s.name.c_str(), game::bench_outcome_name(outcome), code);
    if (!m.lines.empty()) m.lines.emplace_back();
    for (std::string& l : game::bench_result_lines(s.name, outcome, json, m.report)) m.lines.push_back(std::move(l));
    if (outcome == game::BenchOutcome::Cancelled && !m.queue.empty()) {
        m.lines.emplace_back();
        m.lines.push_back(std::to_string(m.queue.size()) + " more scene(s) not run (cancelled).");
        m.queue.clear();
    }
    if (!m.queue.empty() && start_bench_scene()) return;
    bench_menu_done();
}

void App::bench_menu_done() {
    std::vector<std::string> lines = bench_menu_.lines;
    lines.insert(lines.end(), {"", "Reports folder:", "  " + bench_reports_dir()});
    ui_.front.set_bench_results(utf32_lines(lines));
    show_app_window(win_.native_handle(), true);
}

}  // namespace alamo_game_app
