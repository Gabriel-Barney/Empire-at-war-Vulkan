#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "alamo/game/save_checkpoint.hpp"
#include "alamo/game/sim_owner.hpp"

namespace alamo::game {

// Coordinates async save eligibility probes (#1928) and consistent save checkpoints (#1929) across main <-> SimOwner.
// Stored via std::unique_ptr inside SaveDialogs (menu_state.hpp) so App gains 0 members.
class SessionSaveCoordinator {
public:
    SessionSaveCoordinator();
    ~SessionSaveCoordinator();

    SessionSaveCoordinator(const SessionSaveCoordinator&) = delete;
    SessionSaveCoordinator& operator=(const SessionSaveCoordinator&) = delete;

    // #1928 (14a): Async save eligibility probe tagged with (request_id, session_gen, mode_instance, dialog_instance).
    // Coalesces duplicate outstanding probes for the same (session_gen, mode_instance, dialog_instance).
    bool begin_eligibility_probe(SimOwner& owner, uint64_t session_generation, uint64_t mode_instance,
                                 uint64_t dialog_instance);
    void cancel_eligibility_probe(uint64_t dialog_instance = 0);
    std::optional<SaveEligibilityResult> poll_eligibility();
    bool eligibility_pending() const;

    // #1929 (14b): Async save checkpoint capture & conditional post-write CRC commit.
    bool request_save_checkpoint(SimOwner& owner, SaveCheckpointRequest req);
    std::optional<SaveCheckpointResult> poll_save_checkpoint();
    bool checkpoint_pending() const;
    bool commit_saved_crc(SimOwner& owner, uint64_t session_generation, CrcRecord rec);

    // Retires all outstanding probes/checkpoints (on session end or swap).
    void cancel_all();
    uint64_t active_dialog_instance() const;
    uint64_t next_request_id();

private:
    // Thread-safe state with std::shared_ptr<State> so lambdas queued on SimOwner never dangle if coordinator is destroyed.
    struct State;
    std::shared_ptr<State> state_;
};

// Extracts LoadedSessionSnapshot from a ready GameSession on the owner thread.
LoadedSessionSnapshot extract_loaded_session_snapshot(GameSession& session);

// #1930 (14c): Park outgoing owner at a completed tick (syncing AI lane without collecting), construct/restore
// candidate on a fresh SimOwner, keep candidate events private; on failure/cancel destroy candidate on candidate's
// owner and resume parked owner intact; on success join outgoing owner BEFORE promoting candidate.
bool restore_replacement_session(std::unique_ptr<SimOwner>& active, SimOwnerConfig candidate_cfg,
                                 SimOwnerHooks candidate_hooks, LoadedSessionSnapshot& out_snap,
                                 bool* out_different_data, std::string* out_err,
                                 uint32_t park_timeout_ms = 5000);

}  // namespace alamo::game
