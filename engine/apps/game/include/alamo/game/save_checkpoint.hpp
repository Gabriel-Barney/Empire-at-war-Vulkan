// #1929: Pure save checkpoint value types and helpers (no SimOwner dependency).
// Separates owner-thread sim checkpoint capture (detached CRC snapshot, zero CrcLog mutation) from
// presentation v5 chunk patching and atomic file writing.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/save_file.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/game/session_spec.hpp"

namespace alamo::game {

class GameSession;

struct GamePresentationSaveData {
    std::vector<uint8_t> presentation;
    bool has_presentation = false;
    std::optional<bool> build_tab_space;
    std::vector<uint8_t> overlay;
    bool has_overlay = false;
};

struct SaveEligibilityResult {
    uint64_t request_id = 0;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t dialog_instance = 0;
    uint64_t sim_frame = 0;
    bool allowed = false;
    std::string blocker_reason;
    bool cancelled = false;
    bool reused_cache = false;
};

struct SaveCheckpointRequest {
    uint64_t request_id = 0;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    std::string name;
    std::string title;
    int64_t saved_at = 0;
    std::string dir;
    bool autosave = false;
};

struct SaveCheckpointResult {
    uint64_t request_id = 0;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t save_tick = 0;
    bool ok = false;
    bool refused = false;
    bool cancelled = false;
    std::string err;
    SaveFile file;
    CrcRecord pending_crc;
    bool has_pending_crc = false;
};

struct LoadedSessionSnapshot {
    SessionSpec spec;
    bool loaded = false;
    bool loaded_with_different_data = false;
    bool in_battle = false;
    int32_t local_player = 0;
    std::string playthrough;
    int64_t playthrough_started = 0;
    bool pause_requested = false;
    bool story_running = false;
    bool galactic_ai_running = false;
    uint64_t frame = 0;
    uint64_t mode_instance = 0;
    std::optional<std::vector<uint8_t>> loaded_presentation;
    bool loaded_build_tab_space = false;
    std::optional<std::vector<uint8_t>> loaded_overlay;
};

bool patch_game_chunk_presentation(SaveFile& sf, const GamePresentationSaveData& pres, std::string* err = nullptr);

// Owner-thread checkpoint capture: syncs the tactical AI lane (without advancing lane_collect), revalidates
// check_save(), captures the SaveFile, and snapshots a detached CrcRecord without mutating CrcLog.
SaveCheckpointResult capture_save_checkpoint(GameSession& session, const SaveCheckpointRequest& req);

// Validates cp.ok and destination path, patches v5 presentation bytes onto cp.file, and writes atomically.
bool write_checkpoint_file(SaveCheckpointResult& cp, const GamePresentationSaveData& pres, const std::string& dir,
                           std::string_view name, std::string* path_out = nullptr, std::string* err = nullptr);

}  // namespace alamo::game
