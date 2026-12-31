#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "alamo/terrain/ted.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/vfs/mod_registry.hpp"
#include "game_display.hpp"

namespace alamo_game_app {

// Borrowed data stays on the presentation thread through serialization of the current frame.
struct AbShot {
    uint64_t sim_tick = 0, battle_frame = 0;
    std::string screen, sim_thread, map, campaign;
    bool paused = false, fog_of_war = false;
    std::optional<uint32_t> seed;
    const alamo::terrain::Environment* environment = nullptr;
    uint32_t environment_index = 0;
    std::optional<alamo::ui::CameraParams> camera;
    uint32_t width = 0, height = 0;
    int32_t ui_scale = 0;
    std::vector<std::string> active_dialogs;
    size_t selection_count = 0;
    uint32_t draws = 0, instances = 0;
    std::span<const alamo::vfs::ModDescriptor> mods;
    alamo::game::VideoProfile video;
    bool detail_options = false;

    std::string json() const;
    bool write(const std::string& path, std::span<const uint8_t> rgba, bool exclusive) const;
};

// One line and one response per connection. The render thread calls poll only on frames
// available for readback, then finish after both files have been closed.
class AbControl {
public:
    AbControl();
    ~AbControl();
    bool open(uint16_t port, const std::string& png_dir);
    uint16_t port() const;
    std::string poll();
    void finish(bool success);

private:
    struct Server;
    std::unique_ptr<Server> server_;
};

}  // namespace alamo_game_app
