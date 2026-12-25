#pragma once
// [port] alamo_game's own exit codes beside 0 (ended normally), 1 (failed) and 2 (bad arguments); the Command Center
// (launcher/src/runner.rs crash_name) and Play.exe name them. docs/DECISIONS.md "GPU device loss: save, say so, exit".
#include <cstdint>

namespace alamo::game {

// The GPU device was lost. "GPU" in ASCII under 0xE0, the range Windows leaves to applications (0xE06D7363 is the C++ one).
inline constexpr uint32_t kGpuLostExitCode = 0xE0475055u;

}  // namespace alamo::game
