// alamo_game App: --smoke dedicated (#2046), a Galactic Conquest on the dedicated sim thread (--sim-thread dedicated)
// driven through the App: the session runs on the SimOwner and the App holds no inline GameSession. Checked at each step
// (a failed check: a "note:" line, smoke_ok = false; a step that cannot continue stops the run):
//   1. the first custom campaign (ALAMO_SMOKE_CAMPAIGN_SET picks another) starts on the dedicated sim thread and its
//      published ticks advance on the galactic map;
//   2. the pause key holds the owner's ticks and a second press resumes them;
//   3. the holocron (advisor key, then the tech tree page) opens from the published panels and Esc closes it;
//   4. Save from the in-game menu's action writes a file through the owner's checkpoint, and Load of it replaces the
//      session on the same dedicated host: the galaxy runs on from the save's tick;
//   5. the run ends with the dedicated session still running, so App::shutdown stops it (no end_session first).
// There is no presentation-on/off check: the dedicated sim thread records no command stream (App::crc_check).
// PNGs (--png-dir): game_smoke_dedicated_*.png. Saves: --saves-dir (default <png-dir>/saves).
#include <filesystem>
#include <memory>

#include "script_steps.hpp"

namespace alamo_game_app::script {

namespace {

constexpr const char* kSaveName = "smoke_dedicated";
constexpr uint64_t kTicksToRun = 30;  // ticks the galaxy must advance to count as running

void fail(AppProbe& a, const std::string& step, const std::string& why) {
    std::fprintf(stderr, "dedicated: %s: FAILED: %s\n", step.c_str(), why.c_str());
    a.control().notes.push_back("dedicated " + step + ": " + why);
    a.control().smoke_ok = false;
}
bool stop(AppProbe& a, const std::string& step, const std::string& why) {
    fail(a, step, why);
    a.control().failed = true;
    a.quit();
    return true;
}

// Waits until the dedicated galaxy's published tick is kTicksToRun past where it was when the step began.
ScriptStep step_galaxy_runs(std::string name) {
    auto from = std::make_shared<std::optional<uint64_t>>();
    return step_wait(std::move(name), [from](AppProbe& a) {
        if (!a.dedicated_live()) return stop(a, "galaxy runs", "the session is not on the dedicated sim thread");
        if (!*from) *from = a.live_tick();
        return a.live_tick() >= **from + kTicksToRun;
    }, 3000);
}

}  // namespace

void add_dedicated_steps(std::vector<ScriptStep>& s) {
    s.push_back(step_shot("game_smoke_dedicated_menu.png"));
    // 1. the campaign, started as the custom staging dialog's Play does.
    s.push_back(step_wait("start the campaign", [](AppProbe& a) {
        std::error_code ec;
        std::filesystem::remove(host_path(save_path(a.saves_dir(), kSaveName)), ec);  // a re-run's save
        const ui::CampaignMenu menu = ui::build_campaign_menu(a.data().db);
        const std::string want = env_or_empty("ALAMO_SMOKE_CAMPAIGN_SET");
        const ui::CampaignChoice* pick = nullptr;
        for (const auto& set : menu.custom)
            for (const ui::CampaignChoice& c : set.factions)
                if (!pick && (want.empty() || ascii_iequals(c.campaign, want) || ascii_iequals(set.set, want))) pick = &c;
        if (!pick) return stop(a, "start", "no custom campaign" + (want.empty() ? std::string() : " named " + want));
        std::printf("script: dedicated smoke plays %s (%s)\n", pick->campaign.c_str(), pick->faction.c_str());
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::StartCampaign;
        act.campaign = pick->campaign;
        act.faction = pick->faction;
        a.menu_action(act);
        return true;
    }, 10));
    s.push_back(step_wait("galaxy on the dedicated sim thread", [](AppProbe& a) {
        if (a.screen() != Screen::Galactic) return false;
        if (a.session() != nullptr) return stop(a, "start", "the campaign started on the inline session");
        return a.dedicated_live() && a.galactic_settled();
    }, 6000));
    close_auto_holocron(s);  // the campaign-start holocron holds the ticks (#2036: as inline play)
    s.push_back(step_galaxy_runs("galaxy ticks on the owner"));
    s.push_back(step_shot("game_smoke_dedicated_galaxy.png"));

    // 2. pause and resume through the pause key (App::toggle_pause -> ControlOpKind::Pause / Resume).
    s.push_back(step_hotkey("pause key", ui::hk::kPause));
    auto held = std::make_shared<std::optional<uint64_t>>();
    auto frames = std::make_shared<uint64_t>(0);
    s.push_back(step_wait("owner paused", [held, frames](AppProbe& a) {
        if (!a.sim_paused()) return false;
        if (!*held) {
            *held = a.live_tick();
            *frames = a.frames();
        }
        if (a.frames() < *frames + 60) return false;  // two seconds of frames: at most the tick in flight may land
        if (a.live_tick() > **held + 1)
            fail(a, "pause", "the galaxy ran " + std::to_string(a.live_tick() - **held) + " ticks while paused");
        return true;
    }, 600));
    s.push_back(step_hotkey("resume key", ui::hk::kPause));
    s.push_back(step_wait("owner resumed", [](AppProbe& a) { return !a.sim_paused(); }, 300));
    s.push_back(step_galaxy_runs("galaxy ticks after resume"));

    // 3. the holocron from the published panels.
    s.push_back(step_hotkey("advisor key", ui::hk::kDroidAdvisor));
    s.push_back(step_wait("droid log shown", [](AppProbe& a) { return a.info().info_dialog() == ui::dlg::kDroidLog; }, 300));
    s.push_back(step_wait("tech tree page", [](AppProbe& a) {
        a.open_holocron(ui::InfoPage::TechTree);
        return !a.info().info_dialog().empty() && a.info().info_page() == ui::InfoPage::TechTree;
    }, 300));
    s.push_back(step_shot("game_smoke_dedicated_tech_tree.png"));
    s.push_back(step_key("close the holocron", ui::vk::kEscape));
    s.push_back(step_wait("holocron closed", [](AppProbe& a) { return a.info().info_dialog().empty(); }, 300));

    // 4. save through the owner's checkpoint, then load it on the same dedicated host.
    auto written = std::make_shared<uint64_t>(0);
    s.push_back(step_wait("save", [written](AppProbe& a) {
        *written = a.saves_written();
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::SaveGame;
        act.save = kSaveName;
        a.menu_action(act);
        return true;
    }, 10));
    auto saved_tick = std::make_shared<uint64_t>(0);
    s.push_back(step_wait("save written", [written, saved_tick](AppProbe& a) {
        if (a.saves_written() <= *written) return false;
        std::string desc, err;
        if (!read_save_header(save_path(a.saves_dir(), kSaveName), *saved_tick, desc, &err)) return stop(a, "save", err);
        if (*saved_tick == 0) fail(a, "save", "the file holds tick 0");
        std::printf("dedicated: saved %s at tick %" PRIu64 "\n", kSaveName, *saved_tick);
        return true;
    }, 600));
    s.push_back(step_galaxy_runs("galaxy ticks after the save"));
    s.push_back(step_wait("load", [](AppProbe& a) {
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::LoadGame;
        act.save = kSaveName;
        a.menu_action(act);
        return true;
    }, 10));
    s.push_back(step_wait("loaded on the dedicated sim thread", [saved_tick](AppProbe& a) {
        if (a.loaded_save() != save_path(a.saves_dir(), kSaveName)) return false;
        if (a.session() != nullptr) return stop(a, "load", "the save loaded into an inline session");
        if (!a.dedicated_live() || a.screen() != Screen::Galactic) return false;
        if (a.live_tick() < *saved_tick) return false;  // the loaded session's first publication
        std::printf("dedicated: loaded %s, published tick %" PRIu64 "\n", kSaveName, a.live_tick());
        return true;
    }, 1200));
    s.push_back(step_galaxy_runs("galaxy ticks after the load"));
    s.push_back(step_shot("game_smoke_dedicated_loaded.png"));
    // 5. no Quit: the run ends with the dedicated session live (App::shutdown stops its owner).
}

}  // namespace alamo_game_app::script
