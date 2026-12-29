// A consumer borrows the running game for one operation. No session, owner, queue or
// simulation object is returned. The session may be replaced between operations.
#pragma once
#include <functional>
#include "alamo/game/command_admission.hpp"
#include "alamo/game/save_checkpoint.hpp"

namespace alamo::game {

class LiveSessionHost;

enum class SaveStatus { Pending, Refused, Failed, Saved };

struct GameSaveResult {
    SaveStatus status = SaveStatus::Failed;
    uint64_t tick = 0;
    std::string path, error;
};

enum class QuitResult { Unavailable, ShowResults, Pending };

class RunningGame {
public:
    using Accepted = std::function<void(const AdmissionAck&)>;
    explicit RunningGame(AdmissionHost& host) : host_(host) {}
    using Reconcile = std::function<void(std::span<const AdmissionAck>)>;
    RunningGame(AdmissionHost& host, GameSession& session, Reconcile reconcile = {})
        : host_(host), session_(&session), reconcile_(std::move(reconcile)) {}
    RunningGame(AdmissionHost& host, LiveSessionHost& live) : host_(host), live_(&live) {}

    explicit operator bool() const { return session_ || live_; }
    bool accepting() const;
    // Dedicated play has published unit responses only in battle.
    bool has_order_audio(bool battle_active) const { return session_ || (live_ && battle_active); }
    uint64_t mode_instance() const;

    // Local feedback runs once at acceptance, before the owner may return a refusal.
    // Only Accepted is pending. An inline operation consumes its terminal reply here.
    AdmissionAck order(AdmissionRequest request, const Accepted& accepted = {}) const;
    AdmissionAck control(ControlRequest request) const;
    std::vector<AdmissionAck> poll() const;
    // Each frame either executes an inline schedule or consumes dedicated publications.
    void step(SimGateInput gate, const std::function<void(const SimTickPlan&)>& advance,
              const std::function<void()>& present) const;
    // A successful inline load hands a parked owner to the caller for retirement.
    // An empty campaign loader keeps replays and non-opted-in games inline.
    using CampaignLoader = std::function<bool(const std::string&)>;
    bool load(const std::string& path, const std::function<bool()>& load_inline,
              const CampaignLoader& load_campaign, std::string& error) const;
    GameSaveResult save(SaveCheckpointRequest request) const;
    std::optional<SaveCheckpointResult> poll_save() const;
    GameSaveResult finish_save(SaveCheckpointResult& checkpoint, const GamePresentationSaveData& presentation,
                               const std::string& directory, const std::string& name) const;
    QuitResult quit_skirmish() const;

private:
    AdmissionHost& host_;
    GameSession* session_ = nullptr;
    LiveSessionHost* live_ = nullptr;
    Reconcile reconcile_;
};

}  // namespace alamo::game
