#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "alamo/game/options_profile.hpp"
#include "alamo/game/session_swap.hpp"
#include "alamo/ui/credits_roll.hpp"
#include "alamo/ui/gui_menus.hpp"

namespace alamo::game {

// Save and load dialogs share the folder and the path of the running session with replay and autosave.
struct SaveDialogs {
    std::string directory;
    std::string loaded_path;  // empty for a new game
    std::string different_data;  // path awaiting "Load anyway"
    std::string dedicated_pending;  // #2041: the save name of a LiveSessionHost::request_save in flight (dedicated play)
    std::optional<SaveCheckpointResult> dedicated_checkpoint;  // its answer, to be written in this frame
    uint64_t written = 0, loaded = 0;
    std::unique_ptr<SessionSaveCoordinator> async_ops;

    SessionSaveCoordinator& coordinator() {
        if (!async_ops) async_ops = std::make_unique<SessionSaveCoordinator>();
        return *async_ops;
    }

    void entered(std::string path, bool from_save) {
        loaded_path = std::move(path);
        if (from_save) ++loaded;
    }
};

class MenuState {
public:
    bool paused = false;
    std::size_t movie_index = 0;  // next intro movie
    ui::CreditsRoll credits;
    bool credits_movie = false;  // the loop behind the roll is open
    SaveDialogs saves;
    OptionsProfile options;
    std::string options_path;  // live play only

    // #318 t03: present one frame of progress before starting the campaign or reading the save.
    bool defer(const ui::MenuAction& action) {
        if (replaying_) return false;
        pending_ = action;
        return true;
    }

    void run_pending(auto&& handle) {
        if (!pending_) return;
        auto action = std::exchange(pending_, std::nullopt);
        replaying_ = true;
        handle(*action);
        replaying_ = false;
    }

private:
    std::optional<ui::MenuAction> pending_;
    bool replaying_ = false;
};

}  // namespace alamo::game
