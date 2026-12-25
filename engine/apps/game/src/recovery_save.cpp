#include "alamo/game/recovery_save.hpp"

#include <algorithm>
#include <optional>
#include <thread>

#include "alamo/game/game_session.hpp"
#include "alamo/game/live_session_host.hpp"
#include "alamo/game/save_checkpoint.hpp"
#include "alamo/game/save_games.hpp"

namespace alamo::game {

std::string recovery_save_name(const std::string& dir, int64_t now) {
    std::string base = "Recovery - " + format_local_time(now);
    std::replace(base.begin(), base.end(), ':', '.');  // not allowed in a file name
    std::string name = base;
    for (int n = 2; save_exists(dir, name); ++n) name = base + " (" + std::to_string(n) + ")";
    return name;
}

namespace {
// The slot to write, or the reason there is none.
RecoverySave recovery_slot(const std::string& dir, int64_t now) {
    RecoverySave out;
    if (dir.empty()) out.reason = "no saved games folder";  // [port-text: shown through port_text]
    else out.name = recovery_save_name(dir, now);
    return out;
}
}  // namespace

RecoverySave write_recovery_save(GameSession& session, const std::string& dir, const std::string& title, int64_t now) {
    RecoverySave out = recovery_slot(dir, now);
    if (!out.name.empty()) out.written = save_game(session, dir, out.name, title, now, &out.path, &out.reason);
    return out;
}

RecoverySave write_recovery_save(LiveSessionHost& live, const GamePresentationSaveData& pres, const std::string& dir,
                                 const std::string& title, int64_t now, std::chrono::milliseconds timeout) {
    RecoverySave out = recovery_slot(dir, now);
    if (out.name.empty() || live.owner_stopped(&out.reason)) return out;
    SaveCheckpointRequest req;
    req.name = out.name;
    req.title = title;
    req.saved_at = now;
    req.dir = dir;
    if (!live.request_save(std::move(req))) {
        out.reason = "another save was still being written";  // [port-text: shown through port_text]
        return out;
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::optional<SaveCheckpointResult> cp = live.poll_save_checkpoint();
    while (!cp && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        cp = live.poll_save_checkpoint();
    }
    if (!cp || cp->cancelled) {
        out.reason = "the simulation did not answer";  // [port-text: shown through port_text]
        return out;
    }
    out.written = write_checkpoint_file(*cp, pres, dir, out.name, &out.path, &out.reason);
    return out;
}

}  // namespace alamo::game
