#pragma once
#include <string>

namespace alamo::game {

class GameSession;

namespace detail {
// Finalize a benchmark session at its current tick. Only a completed write records the save CRC.
bool write_bench_save(GameSession& session, const std::string& out, std::string* err);
}  // namespace detail

}  // namespace alamo::game
