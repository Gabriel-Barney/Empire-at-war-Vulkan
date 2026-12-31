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
    bool settled = true;
    uint32_t pending_pipelines = 0;
    uint32_t translation_pending = 0;
    uint32_t pending_assets = 0;
    std::span<const alamo::vfs::ModDescriptor> mods;
    alamo::game::VideoProfile video;
    bool detail_options = false;

    std::string json() const;
    bool write(const std::string& path, std::span<const uint8_t> rgba, bool exclusive) const;
};

// Owned frame payload ready to encode and write off the presentation thread.
struct PendingAbShot {
    std::string path;
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
    std::string json;
    std::string screen;
    uint32_t draws = 0, instances = 0;
};

// One line and one response per connection. The render thread calls poll only on frames
// available for readback, then finish after both files have been closed. Also owns the
// single-worker FIFO PNG writer for asynchronous local shots.
class AbControl {
public:
    AbControl();
    ~AbControl();
    bool open(uint16_t port, const std::string& png_dir);
    uint16_t port() const;
    void set_settle_timeout_ms(uint32_t ms);
    std::string poll(bool settled = true);
    void finish(bool success);

    void enqueue_shot(PendingAbShot shot);
    bool flush_shots();

private:
    struct Server;
    struct Writer;
    std::unique_ptr<Server> server_;
    std::unique_ptr<Writer> writer_;
    uint32_t settle_timeout_ms_ = 15000;
};

}  // namespace alamo_game_app
