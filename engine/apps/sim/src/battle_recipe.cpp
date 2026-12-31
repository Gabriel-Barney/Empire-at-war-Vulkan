#include "alamo/sim/battle_recipe.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/vfs/vfs.hpp"

namespace alamo::sim {
namespace {

struct ConflictPolicy {
    bool tactical = true;
    bool fight_ai = false;
    bool skip_human = false;
};

void conflicts(SessionOptions& session, ConflictPolicy policy, BattleSettings settings) {
    auto& b = session.battle;
    b.tactical = policy.tactical;
    b.conflict.human_choice = policy.tactical ? galactic::BattleChoice::Fight : galactic::BattleChoice::AutoResolve;
    b.conflict.fight_ai_battles = policy.fight_ai;
    b.battle.skip_human_units = policy.skip_human;
    b.battle.settings = settings;
}

void fixed_map(SessionOptions& session, const terrain::MapData& map, bool skirmish, bool map_rules,
               bool control_points, uint32_t max_frames) {
    session.map_loader = [&map](const std::string&, terrain::MapData& out) {
        out = map;
        return true;
    };
    auto& b = session.battle.battle;
    b.skirmish = skirmish;
    b.skirmish_map = map_rules;
    b.control_point_domination = control_points;
    b.max_frames = max_frames;
}

void live_steering(BattleSettings& settings) {
    settings.space_steering = true;
    settings.space_steering_ships = kLiveSteeringShips;
}

}  // namespace

void enable_live_play(BattleSettings& settings, TacticalAiSetup* ai) {
    live_steering(settings);
    settings.parallel_combat = true;
    if (ai) ai->amortize_ai = true;
}

void play_battle(SessionOptions& session, const PlayBattle& play, const FileProvider& files) {
    conflicts(session, {.fight_ai = play.attract, .skip_human = true}, play.settings);
    auto& bo = session.battle;
    bo.conflict.overrun_check = !play.never_auto_resolve;
    bo.fleet_groups = play.fleet_groups;
    auto& b = bo.battle;
    b.end_hold_frames = play.end_hold_frames;
    b.order_interval = play.order_interval;
    b.interventions_enabled = play.interventions;
    if (!play.map) {
        session.map_loader = CampaignBattles::file_map_loader(files);
        b.max_frames = play.max_frames;
        return;
    }
    fixed_map(session, *play.map, true, play.map_rules, play.land && play.control_points, play.max_frames);
    if (play.map_rules) {
        b.skirmish_options = play.options;
        for (int32_t team : play.teams)
            b.skirmish_slots.push_back({static_cast<int32_t>(b.skirmish_slots.size()), team});
        b.skirmish_team_game = play.map->info.flag_12 != 0;
    }
}

void skirmish_run(SessionOptions& session, const terrain::MapData& map, const SkirmishRun& run) {
    conflicts(session, {.fight_ai = true, .skip_human = run.human >= 0}, run.settings);
    // Map runs end at --ticks and have no lobby. A staged conflict keeps the runner's time limit.
    fixed_map(session, map, run.skirmish, run.map_rules, run.map_rules && run.land && run.control_points,
              run.map_rules ? 0 : run.max_frames);
}

void skirmish_save_run(SessionOptions& session, const terrain::MapData& map, bool skirmish, BattleSettings settings) {
    skirmish_run(session, map, {.skirmish = skirmish, .max_frames = 30 * 480, .settings = settings});
}

void campaign_run(SessionOptions& session, const FileProvider& files, std::string_view mode, BattleSettings settings,
                  int32_t human) {
    // The --human player's units take commands only (UM01: the stand-in sent Tyber walking at frame 482).
    conflicts(session, {.tactical = mode != "auto", .fight_ai = mode == "fight-all", .skip_human = human >= 0}, settings);
    session.map_loader = CampaignBattles::file_map_loader(files);
}

void sweep_battle(SessionOptions& session, const terrain::MapData& map) {
    conflicts(session, {}, {});
    fixed_map(session, map, false, false, false, 0);
    auto& b = session.battle.battle;
    b.order_interval = b.reinforce_interval = 0;  // The sweep supplies every order.
    b.menu_demo = false;
    live_steering(b.settings);
}

void story_sweep(SessionOptions& session) {
    conflicts(session, {.tactical = true}, {});
    session.battle.conflict.human_choice = galactic::BattleChoice::AutoResolve;
    auto& b = session.battle.battle;
    b.order_interval = b.reinforce_interval = 0;
    b.max_frames = 0;
}

void load_battle_data(CampaignBattleOptions& battle, const FileProvider& files, const galactic::GalacticRules& rules,
                      const data::GameConstants& constants, const vfs::Vfs* maps,
                      const std::function<int32_t(std::string_view)>& speech_frames) {
    load_tactical_systems(files, rules, &constants, battle, speech_frames);
    if (maps) {
        battle.map_candidate_source = map_candidate_source(files, [maps](std::string_view glob, bool mod) {
            return maps->list(glob, mod ? vfs::Vfs::kLayerMod : vfs::Vfs::kLayerBase | vfs::Vfs::kLayerMeg);
        });
    }
}

}  // namespace alamo::sim
