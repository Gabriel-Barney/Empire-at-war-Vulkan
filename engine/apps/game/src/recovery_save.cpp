#include "alamo/game/recovery_save.hpp"

#include <algorithm>

#include "alamo/game/game_session.hpp"
#include "alamo/game/save_games.hpp"

namespace alamo::game {

std::string recovery_save_name(const std::string& dir, int64_t now) {
    std::string base = "Recovery - " + format_local_time(now);
    std::replace(base.begin(), base.end(), ':', '.');  // not allowed in a file name
    std::string name = base;
    for (int n = 2; save_exists(dir, name); ++n) name = base + " (" + std::to_string(n) + ")";
    return name;
}

RecoverySave write_recovery_save(GameSession& session, const std::string& dir, const std::string& title, int64_t now) {
    RecoverySave out;
    if (dir.empty()) {
        out.reason = "no saved games folder";
        return out;
    }
    out.name = recovery_save_name(dir, now);
    out.written = save_game(session, dir, out.name, title, now, &out.path, &out.reason);
    return out;
}

}  // namespace alamo::game
