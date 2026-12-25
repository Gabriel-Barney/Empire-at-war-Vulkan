// The GPU device is lost (#1961, #1963): no frame can be drawn again, but the simulation never needed the GPU. The game
// keeps the player's progress, writes a report, says what happened and ends (docs/DECISIONS.md "GPU device loss").
// Nothing here may touch Vulkan.
#include "game_app.hpp"

#include <chrono>
#include <cstdio>
#include <thread>

#include "alamo/crash/crash_handler.hpp"
#include "alamo/game/exit_codes.hpp"
#include "alamo/game/live_session_host.hpp"
#include "bench_threaded.hpp"

namespace alamo_game_app {

namespace {
constexpr std::chrono::seconds kCheckpointWait{10};  // for the dedicated owner to finish its tick and copy its state
}

RecoverySave App::save_on_device_loss() {
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if (bench_active() || demo_session() || (!session_ && !live)) return {};
    const std::string& dir = menu_.saves.directory;
    const int64_t now = unix_now();
    if (session_) return write_recovery_save(*session_, dir, session_title(), now);

    RecoverySave out;
    if (dir.empty()) {
        out.reason = "no saved games folder";
        return out;
    }
    out.name = recovery_save_name(dir, now);
    SaveCheckpointRequest req;
    req.name = out.name;
    req.title = session_title();
    req.saved_at = now;
    req.dir = dir;
    std::optional<SaveCheckpointResult> cp;
    bool asked = false;
    for (const auto deadline = Clock::now() + kCheckpointWait; !cp && Clock::now() < deadline;) {
        if (asked) {
            cp = live->poll_save_checkpoint();
        } else {
            poll_dedicated_save();  // a save the player asked for goes first
            asked = live->request_save(req);
        }
        if (!cp) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!cp || cp->cancelled) {
        out.reason = "the simulation did not answer";
        return out;
    }
    out.written = write_checkpoint_file(*cp, presentation_save_data(), dir, out.name, &out.path, &out.reason);
    return out;
}

void App::end_on_device_loss() {
    const RecoverySave save = save_on_device_loss();
    const std::string saved = save.written          ? "written: " + save.path
                              : save.reason.empty() ? std::string("not needed: no game was running")
                                                    : "not written: " + save.reason;
    const rhi::DeviceCaps& gpu = ctx_.caps();
    char head[256];
    std::snprintf(head, sizeof head, "reason: GPU device lost\ncall: %s\nframe: %" PRIu64 "\nscreen: %s\ndriver: 0x%08X, Vulkan %u.%u.%u\n",
                  ctx_.device_loss().call(), frames_, screen_name(screen()), gpu.driver_version, VK_API_VERSION_MAJOR(gpu.api_version),
                  VK_API_VERSION_MINOR(gpu.api_version), VK_API_VERSION_PATCH(gpu.api_version));
    const std::string text = head + ("gpu: " + gpu.name) + "\nrecovery save: " + saved + "\n";
    const std::string report = crash::write_report("_gpu.txt", text);
    std::fprintf(stderr, "GPU device lost\n%sreport: %s\n", text.c_str(), report.empty() ? "not written" : report.c_str());

    if (live_input()) {
        std::u32string say = port_text(U"The graphics driver stopped responding, so the game has to close.");
        say += U"\n\n";
        if (save.written) {
            say += port_text(U"Your game was saved. Load this save to continue:") + U"\n" + ui::utf8_to_utf32(save.name);
        } else if (save.reason.empty()) {
            say += port_text(U"No game was running, so there was nothing to save.");
        } else {
            say += port_text(U"Your game could not be saved:") + U"\n" + ui::utf8_to_utf32(save.reason);
        }
        if (!report.empty()) say += U"\n\n" + port_text(U"For a bug report, send this file:") + U"\n" + ui::utf8_to_utf32(report);
        audio_.set_app_active(false);
        win_.set_cursor_locked(false);
        set_os_cursor_hidden(false);
        restore_display_mode();
        show_closing_message(win_.native_handle(), say);
    }
    crash::end_process(kGpuLostExitCode);
}

}  // namespace alamo_game_app
