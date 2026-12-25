#pragma once
// [port] #1963: the save written when the game cannot go on though its session is intact (the GPU device was lost). An
// ordinary save under the manual save's rules (GameSession::check_save), in a slot of its own. Touches the session and
// the disk only, never the GPU.
#include <chrono>
#include <cstdint>
#include <string>

namespace alamo::game {

class GameSession;
class LiveSessionHost;
struct GamePresentationSaveData;

struct RecoverySave {
    bool written = false;
    std::string name;    // the save's name in the load dialog
    std::string path;
    std::string reason;  // !written: why, in English
};

// "Recovery - 2026-12-25 14.03", with " (2)", " (3)" ... while `dir` has a save of that name: never one that exists.
std::string recovery_save_name(const std::string& dir, int64_t now);

// The session between two ticks, on the thread that owns it.
RecoverySave write_recovery_save(GameSession& session, const std::string& dir, const std::string& title, int64_t now);
// A session on its own sim thread: its owner captures the state between two ticks, `pres` is the main thread's part. Not
// written when the owner has stopped, still has another save in hand, or does not answer within `timeout`.
RecoverySave write_recovery_save(LiveSessionHost& live, const GamePresentationSaveData& pres, const std::string& dir,
                                 const std::string& title, int64_t now, std::chrono::milliseconds timeout);

}  // namespace alamo::game
