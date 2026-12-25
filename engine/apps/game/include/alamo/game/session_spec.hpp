// alamo_game session spec: what a GameSession is built from, and the one builder that assembles it.
//
//   SessionSpec        every field GameSession::start reads (campaign / skirmish choice, sim switches, host options).
//   SessionChoice      what the player (or the story, the save, the attract controller) chose: the game kind and its
//                      kind's fields.
//   SessionOptions     the host's run options every session of one run shares (alamo_game: --seed, --battle-max-frames,
//                      --fleet-groups; the benchmark save: --bench-seed). session_options_of(spec) reads them back.
//                      gal1 t05: with seed_clock set (alamo_game without --seed), a new front-end campaign or skirmish
//                      draws its own seed from that clock value; the attract demo, a story LOAD_CAMPAIGN (reads the
//                      running game's options back, no clock) and a loaded save keep theirs.
//   make_session_spec  choice + options -> SessionSpec. The front end's campaign / tutorial and skirmish, the attract demo,
//                      a story LOAD_CAMPAIGN reward, a loaded save (GameSession::spec_from_save) and the benchmark save
//                      all go through it, so a new spec field (gal1 t05's per-session seed, gai1 t06's difficulty names)
//                      is set in one place. Tests may still fill a SessionSpec by hand.
//   difficulty_name    difficulty 0..2 -> the fixed DifficultyAdjustments row name (alamo/game/difficulty_rules.hpp, with
//                      difficulty_row: a player's row from its AIPlayerType).
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "alamo/game/difficulty_rules.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/sim/battle_config.hpp"

namespace alamo::terrain {
struct MapData;
}

namespace alamo::game {

enum class SessionKind : uint8_t { Campaign = 0, Skirmish = 1 };

struct SessionSpec {
    SessionKind kind = SessionKind::Campaign;
    // Campaign: CampaignDef name and the human faction ("" = Starting_Active_Player), difficulty 0..2.
    std::string campaign, faction;
    int32_t difficulty = 1;
    // Skirmish: space map and the galaxy (factions / fleets).
    std::string skirmish_map;
    SkirmishSetup skirmish;
    std::shared_ptr<const terrain::MapData> skirmish_map_data;  // tests: used instead of loading skirmish_map
    // a skirmish starts straight on its map (CampaignBattles::start_map_battle with BattleConfig::skirmish_map,
    // as alamo_headless --skirmish-ai skirmish and the retail skirmish start, SKIRMISH_SETUP §2): both slots' starting
    // forces (when skirmish_options.starting_units) are its units, the skirmish map rules apply (Income_Stream, per-slot
    // victory, team markers, the option credits). [port, tests only] skirmish_hop = the older scaffold kept for the
    // galactic conflict tests: the human fleet hops to the AI's planet and the battle is that conflict's (battle choice,
    // auto-resolve, retreat), without the skirmish map rules. The front end never sets it. Saved.
    bool skirmish_hop = false;
    // the skirmish game options (the staging screen's IDD_INTERNET_STAGING_DIALOG_ADVANCED_SKIRMISH_OPTIONS);
    // set = false: the GameConstants MP_Default_* values (sim::skirmish_option_defaults). Saved (map battle only).
    sim::BattleConfig::SkirmishOptions skirmish_options;
    // Sim.
    uint32_t seed = 1;
    uint32_t aggressor_period = 600;  // CampaignAggressor for the AI players (0 = off)
    uint32_t battle_max_frames = 27000;
    uint32_t battle_end_hold_frames = 0;  // BattleConfig::end_hold_frames (alamo_game sets it; 0 for tests and the attract demo)
    uint32_t battle_order_interval = 60; // S10 stand-in cadence for AI sides without a tactical AI (human units skipped)
    bool tactical_ai = true;             // A1 BattleAi for the AI players of human battles (needs AI data)
    bool animation = true;               // SimAnimation (needs engine/anim)
    bool galactic_ai = true;             // A2 GalacticAiWorld for the AI players (else / without AI data: CampaignAggressor)
    bool ai_decision_log = false;        // keep the galactic AI's decision texts (galactic_decisions()): they grow all session
    bool story = true;                   // S4 StorySession for campaigns with story plots (attached to the galactic AI)
    // The pending-battle choice of a human conflict (fight / auto-resolve / retreat): false = always Fight (headless,
    // tests); true = the conflict waits (ConflictManager Vote state) for a battle_choice_event in the command stream.
    bool ask_battle_choice = false;
    // OI host: the main-menu attract demo (legacy docs/re/MAIN_LOOP.md §1.5 / legacy docs/re/AUDIO.md §1.6 "AI-vs-AI attract demo") [port]: a
    // space skirmish with no human - the skirmish's player 0 is AI controlled too, AI-vs-AI conflicts are fought (both
    // sides by the tactical AI, else the stand-in cadence) and player 0's fleet hop is a direct setup operation (no
    // command). local_player() stays 0 (the viewpoint). Space maps only (a land map fails start()). The demo's objects run
    // their Lua_Scripts (object-script host on): a DEMO_CONTROLLER runs Demo_Attract_Controller.lua.
    bool attract = false;
    // the campaign's advanced game options (ui::GameOptionsSetup; game_options false = the campaign's own
    // Starting_Credits / tech levels). Credits, start and max tech apply to every player the campaign names; the
    // auto-resolve option (0 always / 1 never / 2 ask / 3 overwhelming odds) is the host's battle prompt rule; game_options
    // with random events off makes the galactic AI's Game.InterventionsEnabled 0.0. [port] Saved in the session
    // descriptor (#914): start() writes the credits and tech into the setup the save's data fingerprint hashes, so a load
    // needs them; the auto-resolve option comes back with them. Retail keeps the record only in the replay header (#472,
    // docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md "Load" [H]), so a retail load asks again.
    bool game_options = false;
    int32_t start_credits = 6000, start_tech = 1, max_tech = 5, auto_resolve_option = 2;
    bool random_events = false;
    // Game.InterventionsEnabled was off in the saved game (save key spec.interventions_off; a story LOAD_CAMPAIGN reward
    // carries it too). interventions_enabled() = the galactic AI's Game.InterventionsEnabled.
    bool interventions_off = false;
    bool interventions_enabled() const { return !interventions_off && (!game_options || random_events); }
    // [port] fleet groups (docs/DECISIONS.md "Fleet groups"): off = retail. Copied into
    // CampaignBattleOptions::fleet_groups; the HUD hotkeys send fleet group commands only while it is on.
    bool fleet_groups = false;
};

// [port] Playtest QA D1: alamo_game holds a won battle 5 s before the summary (the last break-up plays).
inline constexpr uint32_t kBattleEndHoldFrames = 150;

// The host's run options (see the top). Defaults = a SessionSpec's, except the end hold (alamo_game's).
struct SessionOptions {
    uint32_t seed = 1;
    // gal1 t05 (#192): a wall-clock value; set = Campaign and Skirmish choices draw their seed from it, not `seed`.
    std::optional<uint64_t> seed_clock;
    uint32_t battle_max_frames = 27000;
    uint32_t battle_end_hold_frames = kBattleEndHoldFrames;
    uint32_t aggressor_period = 600;
    uint32_t battle_order_interval = 60;
    bool tactical_ai = true, animation = true, galactic_ai = true, story = true;
    // Campaigns only: the Fight / Auto-resolve / Retreat box. A skirmish map battle has no conflict to choose (off).
    bool ask_battle_choice = true;
    bool fleet_groups = false;
};
SessionOptions session_options_of(const SessionSpec& s);

// the campaign's advanced game options (IDD_CAMPAIGN_ADVANCED_OPTIONS_DIALOG accepted = set).
struct CampaignOptions {
    bool set = false;
    int32_t credits = 6000, start_tech = 1, max_tech = 5, auto_resolve = 2;
    bool random_events = false;
};
CampaignOptions campaign_options_of(const SessionSpec& s);

enum class GameKind : uint8_t {
    Campaign,       // a campaign or tutorial from the front end (asks the battle choice when options say so)
    Skirmish,       // a skirmish map battle (front end staging -> buy units; the benchmark save)
    Attract,        // the main-menu AI-vs-AI demo: seed + start count, frames from the cycle, no end hold, no fleet groups
    StoryCampaign,  // a story LOAD_CAMPAIGN reward (options = the running game's, session_options_of)
    Saved,          // a loaded save: every field from the save (saved_kind says campaign or skirmish)
};

struct SessionChoice {
    GameKind kind = GameKind::Campaign;
    // Campaign kinds: CampaignDef name and the human faction ("" = Starting_Active_Player). Saved: faction for both kinds.
    std::string campaign, faction;
    int32_t difficulty = 1;            // clamped to 0..2; StoryCampaign: negative = 1 (the reward's P3 unset)
    CampaignOptions game_options;      // Campaign, StoryCampaign
    bool interventions_off = false;    // StoryCampaign, Saved
    // Skirmish kinds: the map and the slots (factions already resolved by the caller, or "" = the data's default).
    std::string map;
    SkirmishSetup skirmish;
    sim::BattleConfig::SkirmishOptions skirmish_options;
    bool skirmish_hop = false;         // Saved: an older save's galactic-hop skirmish
    // Attract: the controller's start count (added to the seed) and its cycle delay in seconds.
    uint64_t attract_start = 0;
    double attract_cycle_seconds = 0.0;
    SessionKind saved_kind = SessionKind::Campaign;  // Saved
};

SessionSpec make_session_spec(const SessionChoice& choice, const SessionOptions& options);

}  // namespace alamo::game
