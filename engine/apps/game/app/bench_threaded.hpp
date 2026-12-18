// #1910 (11a): Dedicated-owner reduced space replay driver for benchmark overlap verification.
// Owns one SimOwner + owner-side BattleCapture (with TacticalHudCopy) and exchanges immutable
// PublishedSnapshots with BattleView on the main thread without touching GameSession across threads.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "battle_capture.hpp"
#include "game_render.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/ui/hud_components.hpp"

namespace alamo::game {

#ifdef ALAMO_GAME_HAVE_CONTROLS
// Builds the minimal TacticalHudView used by both reduced inline baselines and the reduced dedicated trial
// so copied HUD costs (TacticalHudCopy::capture + clone_immutable) are identical across every side.
TacticalHudView build_reduced_tactical_hud_view(const GameSession& session, const ui::HudConstants& hud_consts,
                                                std::vector<uint32_t>& sel_storage);
#endif

struct HeldTickCameraSample {
    uint64_t frame_index = 0;
    uint64_t held_at_tick = 0;
    double elapsed_ms = 0.0;
    float eye_x = 0.0f;
    float eye_y = 0.0f;
    float eye_z = 0.0f;
};

struct ThreadedBenchConfig {
    const GameData* data = nullptr;
    jobs::JobSystem* sim_js = nullptr;
    std::string save_path;
    StoryTextLookup story_text;
    const commands::CommandRecording* replay = nullptr;
    commands::CommandRecording* record = nullptr;
    const ui::HudConstants* hud_consts = nullptr;
    uint32_t crc_cadence = 0;
    uint64_t max_ticks = 0;
    uint64_t hold_tick = 0;
    uint32_t hold_ms = 0;
};

class ThreadedBenchReplay {
public:
    ThreadedBenchReplay() = default;
    ~ThreadedBenchReplay();

    ThreadedBenchReplay(const ThreadedBenchReplay&) = delete;
    ThreadedBenchReplay& operator=(const ThreadedBenchReplay&) = delete;

    // Starts SimOwner, loads save strictly on owner thread, validates live_space invariants and extracts StartInfo.
    bool start(const ThreadedBenchConfig& cfg, std::string* err);

    // Hands BattleView's pinned immutable tables to the owner's BattleCapture and runs initial seq-0 capture.
    bool attach_view_and_capture_initial(const BattleView& bview, const GameData& data, std::string* err);

    // Drains all newly completed publications from SimOwner into BattleView on the main thread (non-blocking).
    // Returns the number of tick publications drained (seq > 0).
    uint32_t drain_into(BattleView& bview, uint64_t& last_frame_out, uint64_t& last_tick_out,
                        uint64_t& last_completed_ns_out, uint64_t& prior_completed_ns_out, uint32_t& period_ms_out);

    void record_held_camera(uint64_t frame_index, double elapsed_ms, float x, float y, float z);

    // Writes independent per-thread owner tick timings (logic, capture, HUD copy, publish, lateness, bytes, held).
    bool write_owner_ticks_csv(const std::string& path) const;

    SimOwner& owner() { return owner_; }
    const SimOwner& owner() const { return owner_; }
    const BattleView::StartInfo& start_info() const { return start_info_; }
    uint64_t start_frame() const { return start_frame_; }
    uint32_t seed() const { return seed_; }
    uint32_t crc_cadence() const { return crc_cadence_; }
    uint64_t current_frame() const { return current_frame_; }
    uint64_t published_ticks() const { return published_ticks_; }
    const std::vector<HeldTickCameraSample>& held_samples() const { return held_samples_; }

private:
    struct OwnerTickHudMeta {
        uint64_t seq = 0;
        double hud_copy_ms = 0.0;
        size_t hud_alloc_bytes = 0;
        size_t hud_retained_bytes = 0;
        double battle_capture_ms = 0.0;
    };

    SimOwner owner_;
    BattleView::StartInfo start_info_;
    const ui::HudConstants* hud_consts_ = nullptr;
    uint64_t start_frame_ = 0;
    uint32_t seed_ = 0;
    uint32_t crc_cadence_ = 1;
    uint64_t current_frame_ = 0;
    uint64_t published_ticks_ = 0;

    // Owned exclusively by the owner thread after attach_view_and_capture_initial().
    std::unique_ptr<BattleCapture> capture_;
    std::vector<uint32_t> sel_scratch_;
    mutable std::mutex meta_mu_;
    std::vector<OwnerTickHudMeta> hud_meta_;
    std::vector<HeldTickCameraSample> held_samples_;
};

}  // namespace alamo::game