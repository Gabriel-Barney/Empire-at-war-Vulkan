// Shared inputs and session for the directed sweeps (#1668, #2430).
#pragma once
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/data/game_database.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/jobs/jobs.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/vfs/vfs.hpp"

namespace alamo_headless::sweep {

using namespace alamo;

struct Args {
    std::string kind, game_dir, map, factions, out, exit_at;
    std::vector<std::string> game_args, types;
    int32_t workers = 0;
    uint32_t seed = 1, limit = 0, group = 3, batch = 25;
    bool resume = false, quiet = false, flat_arena = false;
    bool scripts = false;  // --sweep-scripts (#1858): every scripted type of the battle kind, not the unit groups
    bool production() const { return kind == "galactic" || kind == "galactic-synthetic"; }
    bool perception() const { return kind == "perception" || kind == "perception-synthetic"; }
};

struct Data {
    std::unique_ptr<FileProvider> files;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    galactic::GalacticRules rules;
    galactic::ConflictRules crules;
    std::unique_ptr<sim::BattleCatalog> catalog;
    galactic::GalacticSetup setup;
    terrain::MapData map;
    std::string map_name;
    bool land = false, synthetic = false;
    bool story = false;  // #1869: --sweep story / story-synthetic
    const vfs::Vfs* vfs = nullptr;  // the game data's VFS (null: the synthetic data)
};

// One session: the galaxy, then a map battle with no forces held open, the map's units of both sides removed.
struct Session {
    std::unique_ptr<sim::SimHost> host;
    std::unique_ptr<sim::CampaignBattles> battles;

    bool start(Data& d, jobs::JobSystem& js, const Args& a, std::string& err);
};

bool unit_fits(const Data& d, uint32_t t);
std::string json_string(std::string_view s);
std::string json_strings(const std::vector<std::string>& v);
std::string json_number(double v);

std::string production_probe(const Data& d, const Args& a, uint32_t type);
bool perception_probes(Data& d, const Args& a, std::vector<std::string>& entries, std::string& err);

}  // namespace alamo_headless::sweep
