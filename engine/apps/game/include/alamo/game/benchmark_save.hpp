// BM3 (side goal "repeatable benchmark"): game-made benchmark saves, render-free (the exe's `--bench-new-save` and
// `--bench-maps`, and their tests).
//
//   alamo_game --bench-new-save FILE --bench-map MAP [--bench-human FACTION] [--bench-ai FACTION] [--bench-scale N]
//              [--bench-save-after T] [--bench-seed S] [--workers N] [--game DIR] [MODPATH=..]
//       Builds a skirmish session (the human's idle fleet or army against the AI's, both repeated N times: the map decides
//       space or land), runs it until the battle is on the mode stack plus T more ticks, and writes the save to FILE.
//       The save's descriptor leaves out the machine's game-data folder and the file carries no wall-clock time, so the same
//       arguments give the same bytes on any machine. `alamo_game --bench-make S.abench --bench-save FILE` turns it into a
//       scenario (benchmark_scenario.hpp); the manifest's `make` line records these arguments so
//       `alamo_game --bench-regen S.abench` can remake the save when the sim, the save format or the game data changed.
//       The human side takes no orders in a benchmark run, so it only defends: the AI side attacks.
//   alamo_game --bench-maps
//       One line per official skirmish map: space / land, the size, water (type, height, share of the terrain under it,
//       reflection / refraction settings) and the environment's sky domes, with the placed nebula / cloud / field objects.
//       The way the nebula and water scenes were picked.
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "alamo/game/benchmark.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/jobs/job_system.hpp"

namespace alamo::game {

class GameSession;
// Submit the human fleet's select and attack-move orders to the normal command pipeline.
bool bench_order_engage(GameSession& session, std::string* err);

struct BenchNewSave {
    std::string out;                  // --bench-new-save FILE ("" = not requested)
    std::string map;                  // --bench-map (a _MP_SPACE_* or _MP_LAND_* skirmish map)
    std::string campaign;             // --bench-campaign (a galactic campaign name, mutually exclusive with --bench-map)
    std::string faction;              // --bench-faction (campaign human faction; "" = Starting_Active_Player)
    int32_t difficulty = 1;           // --bench-difficulty (0..2, campaign difficulty)
    // [name-ok: the benchmark command line's default factions (any faction name is accepted), recorded in the scenes' make lines]
    std::string human = "Empire", ai = "Rebel";  // --bench-human / --bench-ai
    uint32_t scale = 1;               // --bench-scale N: the default forces of both sides repeated N times (1..16)
    uint32_t ships = 0;               // --bench-ships N: space only, N capital / frigate / corvette ships a side (bench_ship_fleet), not the default forces
    uint64_t save_after = 300;        // --bench-save-after T: ticks after the battle (or campaign) started
    uint32_t seed = 1;                // --bench-seed S
    bool maps = false;                // --bench-maps
    bool live_space = false;          // recipe only, a second AI fleet on the opposing team
    bool live_land = false;           // recipe only, realtime land skirmish benchmark
    bool active() const { return !out.empty() || maps; }
};

// Parses the flag at args[i] (advancing i past its value). 1 = consumed, 0 = not one of these flags, -1 = bad value.
int parse_bench_new_arg(std::span<const std::string> args, size_t& i, BenchNewSave& o, std::string* err = nullptr);
// #148: the flags parse_bench_new_arg reads (BenchFlag, benchmark.hpp): the table it dispatches through.
std::span<const BenchFlag> bench_new_flags();
// "" when the request can run, else why not.
std::string check_bench_new_save(const BenchNewSave& o);

// Builds the session, runs it to the save point and writes `o.out`. False + *err. *summary: one line for the log.
bool make_bench_save(const GameData& data, jobs::JobSystem& js, const BenchNewSave& o, std::string* summary, std::string* err);

// --bench-regen S.abench (a `host game` scenario whose `make` line holds the --bench-new-save arguments, without the output file):
// makes the session again as the manifest says and writes it next to the manifest as <name>.regen.alsv (*tmp_save). The exe then runs
// `--bench-make S --bench-save <that file>` (the scenario's own settings and camera) and deletes the file. False + *err.
bool bench_regen_save(GameData& data, jobs::JobSystem& js, const std::string& manifest, std::string* tmp_save, std::string* summary,
                      std::string* err);

// --bench-maps: the listing, one line per map, in the skirmish list's order (space maps, then land maps).
std::vector<std::string> bench_map_lines(const GameData& data);

}  // namespace alamo::game
