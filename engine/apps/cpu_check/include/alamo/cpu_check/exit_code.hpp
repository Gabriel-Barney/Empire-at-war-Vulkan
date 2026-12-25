#pragma once
// The exit code of a shipped program that refuses to start on this CPU or Windows version ("CPU" in ASCII, like
// game::kGpuLostExitCode). The Command Center names it (launcher/src/runner.rs).
#include <cstdint>

namespace alamo::cpu_check {

inline constexpr uint32_t kUnsupportedCpuExitCode = 0xE0435055u;

}  // namespace alamo::cpu_check
