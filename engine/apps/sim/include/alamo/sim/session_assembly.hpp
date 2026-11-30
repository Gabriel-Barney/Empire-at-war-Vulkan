// #826 (architecture roadmap #794, phase A3): one session assembly for alamo_game's GameSession and alamo_headless's
// runners (ai_run, battle_run, save_run, skirmish_run), instead of a copy of the chain in each.
//
//   load_session_data   GameDatabase -> ObjectTypeDatabase -> GameObjectTypes -> galactic rules -> conflict rules ->
//                       BattleCatalog, into the host's own members (once per process; sessions share the data).
//   assemble_session    SimHost -> object scripts -> scoring -> start_galactic -> [story] -> animation -> battle options
//                       -> CampaignBattles (+ attach) -> [story] -> galactic AI. Every step a host had is an option here
//                       ("Headless and AI defaults" in docs/DECISIONS.md stay explicit choices of each host), and a host's
//                       own steps run at named hook points between them, so each host keeps its construction and hook
//                       order (docs/DECISIONS.md "Testable seams in apps/sim: exception to the current focus").
//
// The session's objects go into the host's own slots (SessionParts), so each host keeps its member and destruction order:
// the galactic AI before the SimHost, the animation before the battles glue that points at it, the battles glue last.
#pragma once
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "alamo/data/game_database.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/sim_host.hpp"
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"
#endif
#ifdef ALAMO_SIM_SESSION_HAVE_GALACTIC_AI
#include "alamo/sim/galactic_ai_wiring.hpp"
#endif

namespace alamo::sim {

// ------------------------------------------------------------------------------------------------- data

// Where the loaded data goes (the host's own members; all required).
struct SessionDataSlots {
    data::GameDatabase* db = nullptr;
    objects::ObjectTypeDatabase* raw = nullptr;
    objects::GameObjectTypes* types = nullptr;
    galactic::GalacticRules* rules = nullptr;
    galactic::ConflictRules* crules = nullptr;
    std::unique_ptr<BattleCatalog>* catalog = nullptr;
};

// Runs one load step: `name` ("game database", "object types", "galactic rules", "conflict rules", "battle catalog")
// and the step, which writes its diagnostics to the vector it is given and returns true when it succeeded.
using SessionDataStage = std::function<bool(const char* name, const std::function<bool(std::vector<std::string>&)>& step)>;
// The plain stage: the first three steps' diagnostics to `diag`, the conflict rules' and the catalog's to `battle_diag`
// (null: `diag` as well). `diag` must not be null.
SessionDataStage session_data_stage(std::vector<std::string>* diag, std::vector<std::string>* battle_diag = nullptr);

struct SessionDataResult {
    enum class Failed { None, Database, ObjectTypes, GalacticRules };
    Failed failed = Failed::None;  // the step that failed (nothing after it ran)
    bool conflict_rules = true;    // load_conflict_rules' result (missing parts keep their defaults either way)
    bool ok() const { return failed == Failed::None; }
};
SessionDataResult load_session_data(const FileProvider& files, const SessionDataSlots& out, const SessionDataStage& stage);

// ------------------------------------------------------------------------------------------------- session

// The host's slots for the session's objects (null pointer: the host does not have that part).
struct SessionParts {
    std::unique_ptr<SimHost>* host = nullptr;               // required
    std::unique_ptr<CampaignBattles>* battles = nullptr;    // required
#ifdef ALAMO_SIM_HAVE_ANIM
    std::unique_ptr<SimAnimation>* animation = nullptr;     // required with SessionOptions::animation
#endif
#ifdef ALAMO_SIM_SESSION_HAVE_GALACTIC_AI
    GalacticAiWiring* galactic_ai = nullptr;                // the galactic AI's battle hooks and world (null: none)
#endif
};

// What the session is built from. The pointers must outlive the session.
struct SessionInputs {
    const objects::GameObjectTypes* types = nullptr;
    jobs::JobSystem* js = nullptr;
    const galactic::GalacticRules* rules = nullptr;
    const galactic::GalacticSetup* setup = nullptr;
    const galactic::ConflictRules* crules = nullptr;
    const BattleCatalog* catalog = nullptr;
    const FileProvider* files = nullptr;  // the animation's models and the story's plots (StoryStart::files)
};

struct SessionOptions {
    SimConfig config;  // seed, players, object_scripts, story_crc
    // Game-object Lua scripts: SimHost::set_object_script_files (null: not called).
    const FileProvider* object_script_files = nullptr;
    // GameScoring: SimHost::set_scoring_script(scoring_files, *scoring_script) (unset: no scoring script), then
    // set_scoring_campaign(*scoring_campaign) when set.
    const FileProvider* scoring_files = nullptr;
    std::optional<std::string> scoring_script;
    std::optional<std::string> scoring_campaign;
    // The story: started when `story` and SessionHooks::story says so; before the battles glue or after its attach and
    // the after_attach hook. `story_required`: a story that does not start fails the assembly (else the session runs
    // without it).
    bool story = false;
    bool story_before_battles = false;
    bool story_required = true;
    // Sim-owned animation (SimAnimation::attach(host, animation_crc)) before the battle options are built.
    bool animation = false;
    bool animation_crc = true;
    // The battles glue: its options (the battle options hook adds to them) and map loader.
    CampaignBattleOptions battle;
    CampaignBattles::MapLoader map_loader;
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    // The tactical AI of fought battles (CampaignBattleOptions::tactical_ai; null: none). Its AI lane comes from
    // ai_lane_defaults() (battle_ai.hpp), which alamo_headless --ai-lane sets for the whole process.
    std::shared_ptr<const TacticalAiSetup> tactical_ai;
#endif
#ifdef ALAMO_SIM_SESSION_HAVE_GALACTIC_AI
    // The galactic AI (needs SessionParts::galactic_ai): `galactic_resolver` as GalacticAiWiring::wire_battle_options;
    // `galactic_ai` starts the world last, from `galactic_ai_start` (assemble_session fills its host, gs and battles).
    bool galactic_resolver = false;
    bool galactic_ai = false;
    GalacticAiStart galactic_ai_start;
#endif
};

// The host's own steps, each at its fixed point in the order (empty: none). A hook returning false fails the assembly.
struct SessionHooks {
    std::function<void(SimHost&)> after_host;                                    // after the object script files, before scoring
    std::function<bool(SimHost&, galactic::GalacticSim&)> after_galactic;        // right after start_galactic
    // Fills the story's start (files are preset to SessionInputs::files); false: no story this session.
    std::function<bool(galactic::GalacticSim&, StoryStart&)> story;
    std::function<void(SimHost&)> after_story;                                   // after the story started
    std::function<bool(SimHost&, galactic::GalacticSim&, CampaignBattleOptions&)> battle_options;
    std::function<void(SimHost&, CampaignBattles&)> after_attach;                // right after CampaignBattles::attach
};

struct SessionResult {
    enum class Failed { None, Galactic, AfterGalactic, Story, BattleOptions, Battles, GalacticAi };
    Failed failed = Failed::None;
    size_t failed_diag_first = 0;  // the failed step's diagnostics start here in the assembly's `diagnostics`
    galactic::GalacticSim* gs = nullptr;
    bool story_started = false;
    bool galactic_ai_started = false;
    // Failed::GalacticAi comes last: the session is otherwise complete (a host may run on without the AI).
    bool ok() const { return failed == Failed::None; }
};

SessionResult assemble_session(const SessionParts& parts, const SessionInputs& in, const SessionOptions& opt,
                               const SessionHooks& hooks, std::vector<std::string>* diagnostics);

}  // namespace alamo::sim
