// Battle policy shared by the game and headless session hosts. The map, files and VFS
// borrowed by the loaders must outlive the session.
#pragma once
#include "alamo/sim/session_assembly.hpp"

namespace alamo::vfs { class Vfs; }

namespace alamo::sim {

struct PlayBattle {
    const terrain::MapData* map = nullptr;  // null for a campaign
    bool map_rules = false, land = false, control_points = false;
    bool attract = false, never_auto_resolve = false, interventions = true, fleet_groups = false;
    uint32_t max_frames = 27000, end_hold_frames = 0, order_interval = 60;
    BattleSettings settings;
    BattleConfig::SkirmishOptions options;
    std::vector<int32_t> teams;
};
void play_battle(SessionOptions& session, const PlayBattle& play, const FileProvider& files);

struct SkirmishRun {
    bool skirmish = false, map_rules = false, land = false, control_points = false;
    int32_t human = -1;
    uint32_t max_frames = 27000;
    BattleSettings settings;
};
void skirmish_run(SessionOptions& session, const terrain::MapData& map, const SkirmishRun& run);
void skirmish_save_run(SessionOptions& session, const terrain::MapData& map, bool skirmish, BattleSettings settings);
void campaign_run(SessionOptions& session, const FileProvider& files, std::string_view mode, BattleSettings settings,
                  int32_t human = -1);
void sweep_battle(SessionOptions& session, const terrain::MapData& map);
void story_sweep(SessionOptions& session);
void enable_live_play(BattleSettings& settings, TacticalAiSetup* ai);

// Keep the host's load point (before assembly in the game, in the battle options hook in headless).
void load_battle_data(CampaignBattleOptions& battle, const FileProvider& files, const galactic::GalacticRules& rules,
                      const data::GameConstants& constants, const vfs::Vfs* maps,
                      const std::function<int32_t(std::string_view)>& speech_frames = {});

}  // namespace alamo::sim
