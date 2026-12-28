// P host (alamo_game): one game session = SimHost + galactic campaign + CampaignBattles (tactical battles of the
// conflicts) + sim-owned animation + the human order routing, all on the deterministic tick. The presentation side
// (renderer, HUD, menus, audio) only reads it between ticks and talks to it through commands.
//
//   start()        Start_Game(galactic) with the campaign / skirmish galaxy, CampaignBattles attached (human conflicts
//                  fought or, with ask_battle_choice, decided by a battle_choice_event; AI-vs-AI auto-resolved; A1
//                  tactical AI for the AI side), SimAnimation (T5.anim) attached, the order / port-event hooks
//                  installed, AI players driven by A2's GalacticAiWorld (CampaignAggressor without AI data), the
//                  StorySession for story campaigns, and for a skirmish the human fleet's opening hop as a command.
//   tick()         one SimHost::tick_once; loop_iteration() the paced variant (FrameSynchronizer).
//   submit()       a local-player order (scheduled, recorded): galactic orders go to GalacticSim, tactical orders to
//                  SimHost::apply and, while a battle runs, through the order hook into the battle (battle_orders.hpp).
//   record / replay  CommandRecording of every drained batch; a replay session built from the same SessionSpec and
//                  the recording reproduces the per-tick CRC log (the presentation-on/off check).
// Battle defaults: BattleConfig::skip_human_units (the human's units and reserves take commands only: orders through
// battle_orders.cpp, reinforcements through Reinforce), stand-in order cadence 60 for AI sides without a tactical AI.
//
// N1 / t09 SAVE / LOAD (owner: n2-game; files and descriptions: save_games.hpp; contract: alamo/sim/save_session.hpp):
//   descriptor   start() calls SimHost::set_session: kind "game.campaign" / "game.skirmish", campaign = the CampaignDef /
//                the skirmish map, data root + VFS args, the player list after the AI assignment (faction, human / AI, AI
//                type, difficulty), the difficulty name, options = every SessionSpec field that changes the simulation
//                ("spec.*", "skirmish.*") plus what the build turned on ("run.galactic_ai", "run.story"), and the data
//                fingerprint (object types + galactic rules / setup + the AI inputs, as alamo_headless). Not for the
//                attract demo.
//   participants as alamo_headless save_run: "ai" (GalacticAiWorld write / read) after the chunks CampaignBattles
//                ("galactic.conflicts", "battles") and SimAnimation ("anim") register, then "game" = this session's own
//                state that later ticks read (pause / pause pending, the land skirmish's Invade sent, a battle choice in
//                flight) and, from v2, the host's presentation state (set_presentation_writer); from v4 the galactic
//                build tab (set_build_tab_source, #1003); from v5 the story fade and bars (set_overlay_writer, #1014).
//   save         save_blocker() (cheap: a real game, SimHost::save_allowed) -> check_save() (a full SimHost::save: also
//                refused when a chunk is written EMPTY - a system whose save has not landed, e.g. "anim", whose read
//                fails, so the save could not be loaded) -> save() hands that save out (kept while nothing ticks).
//   load         spec_from_save(save) -> GameSession(data, js, spec) -> start_from_save(save): start() exactly like a new
//                game (minus the skirmish's opening order, which the saved command queue holds), SimHost::load (refuses
//                another campaign / seed / players / options / game data, names every failing chunk), then this
//                session's "game" chunk state, the cinematic rate lock re-derived from the loaded story, and a replay
//                (replay_after_load) or a recording (record_after_load) continuing the save. A failed load leaves a
//                half-loaded session: discard it. The loaded session resumes paused exactly when the saved one was
//                paused (the Pause command / the GameSession pause state); the in-game menu's pause is the host's.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <atomic>
#include <memory>
#include <thread>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/commands/recording.hpp"
#include "alamo/commands/port_subtypes.hpp"
#include "alamo/core/save_file.hpp"
#include "alamo/galactic/special_systems.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/script_cinematics.hpp"
#include "alamo/game/session_spec.hpp"  // SessionSpec and its builder
#include "alamo/jobs/job_system.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/presentation_events.hpp"
#include "alamo/sim/sim_host.hpp"
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"
#endif
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
#include "alamo/sim/galactic_ai_wiring.hpp"
#endif

namespace alamo::game {

// Developer mode gates new requests only. Replay and saved commands must work without it.
std::optional<commands::EventData> cheat_event(bool developer, std::string_view name, std::string_view args);

// The human's answer to a pending conflict as a port-only command (PortExtension subtype kBattleChoiceSubtype, one byte
// = galactic::BattleChoice); GameSession's port hook hands it to ConflictManager::choose at the command phase.
inline constexpr uint16_t kBattleChoiceSubtype = commands::port_subtype::kBattleChoice;  // "BC"
commands::EventData battle_choice_event(galactic::BattleChoice choice);
// P4 host: the retreat dialog's Autoresolve (IDC_AUTORESOLVE in a tactical battle; retail drives the sim from the GUI
// without a command, legacy docs/re/P4_SIM_SYSTEMS.md §9.3, so the port wraps it in this port event, one byte, for replays).
// The original Withdrawl event (legacy docs/re/COMMANDS.md id 49, no payload, §9.2) is still applied when one arrives; retail
// sends it only from the multiplayer auto-resolve dialog, which the port does not have (docs/DECISIONS.md "Multiplayer code
// removed"). The story summary's Abandon is dead in retail (§9.1): no command. See GameSession::port_event.
inline constexpr uint16_t kTacticalAutoResolveSubtype = commands::port_subtype::kTacticalAutoResolve;  // "TA"
commands::EventData tactical_auto_resolve_event();
// skm2 t01 (SKIRMISH_SETUP 1.1): the Gameplay options Accept's IDC_RADIO_EASY / _MEDIUM / _HARD (one byte, 0..2) as a port
// command, so a replay reproduces it: GameSession::port_event sets the session difficulty and calls Set_Difficulty on every
// non-human AI player of the running game (GameSession::set_ai_difficulty). Retail does it on the GUI thread (0xa0f30 ->
// 0x28d760) with no command.
inline constexpr uint16_t kAiDifficultySubtype = commands::port_subtype::kAiDifficulty;  // "AD"
commands::EventData ai_difficulty_event(int32_t difficulty);
// mcx4 t19 (MCX5_RE_ANSWERS Q3.1, 0x292590 [H]): the custom game options' start / max tech get -1 for a player whose
// faction has a non-zero Displayed_Tech_Level_Adjustment, else 0 (also 0 for no faction).
int32_t custom_tech_offset(const galactic::GalacticRules& rules, uint32_t faction);

struct BattleOrderStats {
    uint64_t routed = 0, rejected = 0, moves = 0, attacks = 0, stops = 0, reinforcements = 0;
};
// P4 host: drained Withdraw / tactical auto-resolve events (diagnostics). Withdraw: accepted = Set_Retreating took it,
// dropped = its result was not 0 (the executor ignores it: the command itself always succeeds, §9.2).
struct PortEventStats {
    uint64_t withdraw = 0, withdraw_accepted = 0, withdraw_dropped = 0;
    uint64_t tactical_auto_resolve = 0, tactical_auto_resolve_refused = 0;
    uint64_t story_esc = 0;  // story Esc commands applied (Story_Handle_Esc offered to the plots)
    uint64_t story_ui = 0, story_ui_dropped = 0;  // L1/S4 wave 1: story UI events applied / dropped (no story, bad payload)
    uint64_t ai_difficulty = 0;  // kAiDifficultySubtype commands applied
    bool cheated = false;  // sticky across save/load, unlike the diagnostic counts
};

// P4 host: the FoC galactic special dialogs (legacy docs/re/P4_SIM_SYSTEMS.md §1-§5). A human's Ground_Activated hero ability
// posts GalacticEventKind::SpecialDialog instead of applying; for the local player GameSession keeps it here until the
// panel answers (a SpecialAbility command) or closes. Presentation state: never hashed, never read by the sim.
struct SpecialDialog {
    uint32_t kind = 0;                    // galactic::kSpecialSlice / kSpecialBlackMarket / kSpecialSabotage /
                                          // kSpecialCorruption / kSpecialHack / kSpecialNeutralize (#71 t08: the
                                          // NeutralizeDialog event, hero = the neutralizer)
    PlanetIndex planet = kInvalidPlanet;  // planet row
    uint32_t planet_id = 0, hero_id = 0;  // galactic object ids (the hero = slicer / buyer / saboteur / defiler / hacker)
    float respawn_seconds = 0.0f;         // black market / slice: the R the apply drew (dequantized q5; 0 = default respawn)
    uint64_t frame = 0;                   // host frame of the event
    bool resume_on_pick = false;           // story paused for this dialog, not a player pause
};
struct SpecialStats {
    uint64_t dialogs = 0, errors = 0, purchases = 0, sabotages = 0, vigilance = 0, hacks = 0, planets_destroyed = 0,
             respawns_scheduled = 0, respawned = 0, applied = 0;
    uint64_t slices = 0, slice_successes = 0, types_unlocked = 0;  // Slice events (any outcome / success), TypeUnlocked
};

// The slice dialog's ability: the first Slicer_Ability (SpecialAbilityClass::Slicer) in the type's <Abilities> list of
// `hero` (a SpecialRules::abilities index), 0xFFFFFFFF when it has none / is not alive.
uint32_t slicer_ability(const galactic::GalacticSim& g, objects::ObjectHandle hero);
// The slice dialog's rows (GalacticSim::slice_entries, candidate order: type, price, chance) for the slicer `hero_id`
// of `player` at `planet`; empty when the hero is gone or has no Slicer ability (REMAINING_GAPS 1.3 step 3).
std::vector<galactic::SliceEntry> slice_rows(const galactic::GalacticSim& g, int32_t player, PlanetIndex planet, uint32_t hero_id);
// A black-market dialog row can be clicked (L1P4_LUA_GAPS 2.3): not purchased and int(price + 0.5) <= int(credits + 0.5).
bool black_market_row_enabled(const galactic::BlackMarketOffer& o, float credits);
// #71 t08: a Neutralize_Hero panel row can be picked when the candidate is eligible and its price fits the credits - the
// rows the AI may draw (0x2814d0, legacy docs/re/GALAB_ABILITIES_RE.md §7.5) and the executor's own checks [M].
bool neutralize_row_enabled(const galactic::NeutralizeCandidate& c, float credits);
bool scripted_prompt(const GameData& data, std::span<const galactic::NeutralizeCandidate> rows);

using StoryTextLookup = std::function<bool(std::string_view id, std::string& out)>;

class GameSession {
public:
    // `data` and `js` must outlive the session. `story_text` (optional) pins an immutable text source before the first
    // story script runs during start() or start_from_save().
    GameSession(const GameData& data, jobs::JobSystem& js, SessionSpec spec, StoryTextLookup story_text = {});
    ~GameSession();
    GameSession(const GameSession&) = delete;
    GameSession& operator=(const GameSession&) = delete;

    // Builds the galaxy and starts the session. `replay` (optional) = a recording to replay instead of live orders
    // (submit() is then ignored by the pipeline); `record` (optional) = where to record. False + diagnostics.
    bool start(std::vector<std::string>* diagnostics = nullptr, const commands::CommandRecording* replay = nullptr,
               commands::CommandRecording* record = nullptr);
    bool started() const { return started_; }
    // The game text table for the story's Lua Add_Dialog_Text lines (sim::StorySession::set_text_lookup). Set before
    // start(): the campaign's plots get it as they load. Unset: text ids show as themselves.
    void set_story_text_lookup(std::function<bool(std::string_view id, std::string& out)> fn);

    bool tick();
#ifdef ALAMO_DEV_TOOLS
    // The visual log viewer rebuilds from the starting save for backwards seeks.
    bool advance_replay_to(uint64_t target);
#endif
    // #1915 (06): advances exactly one tick while stopped() (it stays stopped). False otherwise and in a replay.
    bool single_step_tick();
    bool loop_iteration(uint32_t now_ms);
    commands::SubmitResult submit(commands::EventData ev);
    // Pause / resume (a command-stream entry; see game_session.cpp). True when the request was submitted.
    bool set_paused(bool pause);
    commands::SubmitResult submit_pause(bool pause, bool story = false);
    bool pause_for_story();
    // The player's pause is in effect. A pause in a battle stops the ticks (stopped()); one on the campaign map raises the
    // galaxy's pause counter, as retail does (0x31f870 [H]): the galaxy stands still, while orders, story events and
    // scripts run on.
    bool paused() const { return pause_.stopped || (pause_.galaxy && !in_battle()); }
    bool stopped() const { return pause_.stopped; }
    bool replay_active() const { return replay_; }
    // Deterministic active mode instance id (changes on every galactic <-> battle transition and each new battle).
    uint64_t active_mode_instance() const;
    bool pause_requested() const { return pause_.stopped || pause_.pending || (pause_.galaxy_wanted && !in_battle()); }
    uint64_t pause_events() const { return pause_events_; }

    const SessionSpec& spec() const { return spec_; }
    // #1055: a skirmish map's own planet name (map-info mini 09, e.g. _MP_SPACE_THEMAW -> "The_Maw"), taken from the map
    // when the session starts; "" for other sessions or a map without one. The input of skirmish_map_planet_type.
    const std::string& skirmish_map_planet() const { return map_planet_; }
    // #1920 (09f): Runtime owner assertions catching aliased / callback live-session reads that static lint misses.
    struct ScopedPresentationGuard {
        ScopedPresentationGuard();
        ~ScopedPresentationGuard();
        ScopedPresentationGuard(const ScopedPresentationGuard&) = delete;
        ScopedPresentationGuard& operator=(const ScopedPresentationGuard&) = delete;
    };
    void bind_owner_thread(std::thread::id tid = std::this_thread::get_id());
    void clear_owner_thread();
    void set_assert_on_live_read_violation(bool on);
    uint64_t live_read_violations() const;
    void reset_live_read_violations();
    static bool presentation_read_guarded();

    sim::SimHost& host() { check_live_read(); return *host_; }
    const sim::SimHost& host() const { check_live_read(); return *host_; }
    const galactic::GalacticSim* galaxy() const;
    // GRC 1.3 presentation latch (GalacticSim::consume_reveal_sfx, not hashed): true once after a galactic pre-step
    // revealed a planet on a frame > 0 (the host plays SFXEvent_Planet_Revealed). Finds the galactic mode under a battle.
    bool take_reveal_sfx();
    // ref2 t02 (alamo/sim/presentation_events.hpp): the presentation events of the tick just run (the battle's tactical
    // production begin / cancel / complete), for GameAudioHost::on_events. Collected only after
    // set_presentation_events(true) (alamo_game; tests and replays leave it off). The battle is armed after each tick, so
    // a battle that starts inside a tick reports from its next tick on. Never hashed, saved or read by the sim.
    void set_presentation_events(bool on);
    const sim::PresentationEvents& presentation_events() const { return presentation_; }
    // GRC 1.1: may the local player order a fleet to this planet object (the human hop gate reads the raw revealed byte
    // D +0x2c9)? True for a non-planet id or without a local player (nothing gated).
    bool move_target_revealed(uint32_t planet_id) const;
    sim::CampaignBattles* battles() { check_live_read(); return battles_.get(); }
    const sim::CampaignBattles* battles() const { check_live_read(); return battles_.get(); }
    const sim::TacticalBattle* battle() const { check_live_read(); return battles_ ? battles_->battle() : nullptr; }
    bool in_battle() const { return battle() != nullptr && host_->modes().top_tactical() != nullptr; }
    // The battle has not ticked yet. A loaded save's: [AutoSave], written as its battle begins.
    bool battle_at_start() const;
    // q6 t19 (OBJECT_SCRIPTS §10.3): Lua Hide(true) on an object of the running battle (CampaignBattles::script_hidden).
    // Presentation only: the model, its particles, surface FX and fog ghost, the object's sounds, its radar blip and the
    // mouse pick skip it; nothing here feeds the sim. Also the script cinematics' hides (script_cinematics()).
    bool script_hidden(objects::ObjectId id) const;
    // mcx6 t05 (script_cinematics.hpp): the drawn state of Cinematic_Hyperspace_In / Do_End_Cinematic_Cleanup, fed by the
    // game app from the story's presentation log; reset per battle by the app. Presentation only.
    ScriptCinematics& script_cinematics() { return cinematics_; }
    const ScriptCinematics& script_cinematics() const { return cinematics_; }
    // Lua Hide_Sub_Object on an object of the running battle (CampaignBattles::hidden_sub_objects).
    std::span<const std::string> hidden_sub_objects(objects::ObjectId id) const {
        return battles_ ? battles_->hidden_sub_objects(id) : std::span<const std::string>();
    }
    int32_t local_player() const { return local_player_; }
    // Does the battle view draw the local player's FOW grid and the HideWhenFogged marks? Not in the attract demo: the
    // original films it with the in-game cinematic camera, and every cinematic shot start (0x49b1a0) clears the FOW render
    // option 0x140a12501 that all fog draw paths test, so the demo shows no fog on any map, with or without a
    // DEMO_CONTROLLER reveal (legacy docs/re/MAIN_MENU_BACKGROUND.md §4a, [H] code chain, [M] that the capture is that). Presentation
    // only: the demo's sim fog (targeting, AI) is unchanged.
    bool view_draws_fog() const { return !spec_.attract; }
    const BattleOrderStats& order_stats() const { return order_stats_; }
    uint64_t ticks() const { return ticks_; }
    // Skirmish: the battle ran and ended (the session is over).
    bool skirmish_over() const;
    // Human conflict waiting for the battle choice (SessionSpec::ask_battle_choice), its conflict, and the answer (a
    // command; false when nothing is pending or the submit failed). auto_resolving(): a conflict with the local player
    // is being auto-resolved (ConflictManager AutoRunning), `conflict` its head.
    bool battle_choice_pending() const;
    const galactic::ConflictInfo* conflict_head() const;
    // The local player is the head conflict's attacker or defender: battle_choice_pending and auto_resolving add the
    // conflict state.
    bool local_in_head_conflict() const;
    bool choose_battle(galactic::BattleChoice choice);
    commands::SubmitResult submit_battle_choice(galactic::BattleChoice choice);
    // GALACTIC_DIALOGS §1.4: the banner's one-button test forbids auto-resolving a battle at `planet`: the prompt offers
    // Begin only. The head conflict at `planet` of that kind (`land`): ConflictManager::autoresolve_locked (story lock, AlwaysBypassAutoResolve,
    // exclusions, Prevents_Story_Campaign_Autoresolve); otherwise the story lock (StorySession::autoresolve_locked), false
    // without a running story.
    bool autoresolve_locked(PlanetIndex planet, bool land) const;
    // story t13 (BT §2.9.3 step 2): the one-button pending banner (story_pending_battle_shell) of a LINK_TACTICAL record with
    // P13 = 1 (CampaignBattles::linked_banner_up, the galaxy paused): its record, and Begin = ResumeGame 51 (a command; the
    // record starts at the next hook). False / null when no banner is up or the Begin is already in flight.
    bool linked_banner_pending() const;
    const sim::CampaignBattles::LinkedRecord* linked_banner_record() const;
    bool begin_linked();
    commands::SubmitResult submit_begin_linked();
    bool auto_resolving() const;
    // P4 host request (a command; true when submitted). Its result comes at the command phase (port_event):
    // the tactical IDC_AUTORESOLVE -> CampaignBattles::auto_resolve_battle(issuer) (§9.3).
    bool auto_resolve_battle();
    // [port: Gabriel 2026-11-13] Fleet cohesion (sim::TacticalBattle::set_fleet_cohesion): the local player's preference,
    // sent as a command (commands::kPortFleetCohesionSubtype) to the running battle and again to every later battle
    // while it differs there (after_tick), so it lasts across battles. Not saved [port]: a new session starts loose; a
    // session loaded in a battle takes it from the loaded battle (#912).
    bool set_fleet_cohesion(bool tight);
    commands::SubmitResult submit_fleet_cohesion(bool tight);
    bool toggle_fleet_cohesion() { return set_fleet_cohesion(!fleet_cohesion_); }
    // skm2 t01 (SKIRMISH_SETUP 1.1): the Gameplay options difficulty radio accepted during the game: sends kAiDifficultySubtype
    // (0..2). At the command phase the session difficulty (SessionSpec::difficulty, every skirmish slot's too) becomes d and
    // every non-human AI player gets it: GalacticSim::set_ai_difficulty (the DifficultyAdjustments row), the galactic AI,
    // the running battle (its objects' health and shields rescaled, its tactical AI) and later battles' tactical AI. False
    // when no live session runs or the submit failed (a replay sends nothing: the recorded command does it).
    bool set_ai_difficulty(int32_t difficulty);
    // an AI player's current difficulty 0..2 (a skirmish slot's own, else the session's).
    int32_t ai_difficulty_of(int32_t player) const;
    bool fleet_cohesion() const { return fleet_cohesion_; }
    const PortEventStats& port_stats() const { return port_stats_; }
    // L1/S4 wave 1: a local UI notification for the story (story_ui.hpp) as a command; GameSession::port_event hands it
    // to StorySession::notify_ui with the issuing player at the command phase. False without a story session or when
    // the submit failed.
    bool notify_story_ui(const sim::StoryUiNotification& n);
    // true when the story takes this Esc (sim::StorySession::esc_goes_to_story) and the key was sent as a
    // story Esc command; false = the host goes on with its own Esc handling (pause menu).
    bool story_esc();
    // P4 host: galactic special abilities (SpecialAbility event 13; galactic special_systems.hpp). activate_special =
    // kind 1 (a hero or fleet of the local player at the planet). The dialog answers use the open special_dialog() and
    // close it once submitted: buy_black_market (kind 4, item = SpecialRules::items index, price from bm_offers;
    // refuses purchased rows and int(price + 0.5) > int(credits + 0.5); sends StoryUiEvent::BuyBlackMarket with the
    // item Name first, L1P4_LUA_GAPS 2),
    // sabotage_structure (kind 5, cost from sabotage_cost, R 0 as the retail dialog), hack_super_weapon (kind 7,
    // Hack_Super_Weapon_Cost), corrupt_planet (kind 6, apps/sim CampaignBattles), slice_tech (kind 2, the slice_rows
    // row of `type`: its price and chance, the dialog's R, only-one = a single row; REMAINING_GAPS 1.3.1). Cancel =
    // close_special_dialog (nothing sent). False when nothing was submitted.
    bool activate_special(uint32_t unit_id, uint32_t planet_id);
    const SpecialDialog* special_dialog() const { return dialog_open_ ? &dialog_ : nullptr; }
    void close_special_dialog();
    bool slice_tech(uint32_t type);
    bool buy_black_market(uint32_t item);
    bool sabotage_structure(uint32_t structure_id);
    bool hack_super_weapon();
    bool corrupt_planet(int8_t type);
    // #71 t08 (legacy docs/re/GALAB_ABILITIES_RE.md §7.5): the open Neutralize_Hero panel's candidates (GalacticSim's
    // neutralize_offer when the NeutralizeDialog event came; empty while no such panel is open), and the pick: row `row`
    // -> SpecialAbility kind 3 (neutralize_hero_event). False (nothing sent, the panel stays) for no panel, no such row or
    // a row neutralize_row_enabled refuses.
    const std::vector<galactic::NeutralizeCandidate>& neutralize_rows() const;
    bool neutralize_hero(size_t row);
    // The P4 special events (SpecialDialog .. Slice, incl. TypeUnlocked) of every player since the last call, stream order, for the
    // presentation (SFX / messages). Collected right before T9 (the T2..T8 events), from every later batch the story
    // drains inside T9 (events raised by Lua / story rewards there, StorySession::set_drain_tap) and after each tick.
    std::vector<galactic::GalacticEvent> take_special_events();
    // the galactic events the announcer reacts to (PlanetOwnerChanged, CorruptionChanged, FleetDeparted; aud2 t03:
    // also ProductionBegin / ProductionCanceled / ProductionCompleted for the production SFX; FleetArrived pass-through
    // hops, which mark the departure right after them as a hop, not a move order), since the last call (presentation only).
    std::vector<galactic::GalacticEvent> take_announce_events();
    const SpecialStats& special_stats() const { return special_stats_; }
    // OI host: the Lua presentation's cinematic rate lock (lua::PresentationState::cinematic_rate_lock: cinematic camera
    // or cinematic mode of the story VMs), read right after T9 of every tick (SimHost::set_after_story_hook): it pins
    // the pacing to 30 ticks/s (FrameSynchronizer::set_cinematic_lock) and selects the parity CRC's non-inverted form
    // for this tick's capture (ParityFrameOptions::invert = !lock, legacy docs/re/COMMANDS.md §7.1 step 6). Sim-computed input, so a
    // replay gets the same parity. False without a story session.
    bool cinematic_rate_lock() const { return rate_lock_; }
    uint64_t rate_lock_ticks() const { return rate_lock_ticks_; }  // ticks captured with the lock (diagnostics)
    // Tests: replaces the story presentation as the lock's source (nullptr = back to the story).
    void set_rate_lock_source(std::function<bool()> fn) { rate_lock_source_ = std::move(fn); }
    // the in-game cinematic camera's lock (TSW firing shot, legacy docs/re/TSW_PLANET_DESTROY.md §11.2 step 2: FS +0x37 while
    // the shot runs). Pacing only (30 ticks/s, wins over fast mode): [port] the parity options stay with the story lock,
    // because the shot is presentation (input can skip it) and must not reach a CRC.
    void set_presentation_rate_lock(bool on);
    // OI host: single-player fast mode (the HUD's b_fast_forward / b_fast_forward_t; legacy docs/re/MAIN_LOOP.md §1.5: 120 ticks/s,
    // the cinematic lock wins). Wall-clock pacing only (FrameSynchronizer::set_fast), mirrored into the Lua presentation
    // state (PresentationLog::set_fast_forward); Lua Cancel_Fast_Forward ends it at the next tick; a pause / resume
    // clears it. Never changes what a tick computes.
    void set_fast_forward(bool on);
    bool fast_forward() const { return host_ && host_->pacing().fast(); }
    // A cinematic rate lock can temporarily override the requested fast mode.
    bool fast_forward_active() const { return host_ && !pause_requested() && host_->pacing().rate() == sim::kFastModeRate; }
    // AI / story state (diagnostics).
    bool galactic_ai_running() const;
    bool story_running() const { return host_ && host_->story() != nullptr; }
    uint64_t galactic_ai_orders() const;
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    std::span<const ai::AiDecision> galactic_decisions() const {
        if (const auto* world = galactic_ai_.world()) return world->decision_log();
        return {};
    }
#endif
    // per player the galactic AI type the session gave it ("" = none; empty before start / without the galactic AI).
    const std::vector<std::string>& ai_types() const { return ai_types_; }
#ifdef ALAMO_SIM_HAVE_ANIM
    const sim::SimAnimation* animation() const { check_live_read(); return anim_.get(); }
#endif
    const GameData& data() const { return *data_; }

    // ---- N1 / t09 save / load (see the file comment) ----
    static constexpr const char* kCampaignKind = "game.campaign";
    static constexpr const char* kSkirmishKind = "game.skirmish";
    // "" when this session may be saved now, else why not (no session, the attract demo, a replay, SimHost::save_allowed).
    std::string save_blocker() const;
    // save_blocker(), then a full SimHost::save: "" when the save would load, else why not ("anim: pending ..."). The
    // save is kept for save() until the session ticks or takes a command.
    std::string check_save();
    // The session as a save (description = encode_description(meta)). False + *err with check_save()'s reason.
    bool save(SaveFile& out, const SaveMeta& meta, std::string* err = nullptr);
    // The file save() gave has replaced its destination: the CRC record at the save tick (DECISIONS.md "A save records
    // its CRC when it is written"; neither check_save nor save records one). save_game calls it.
    void save_written();
    // #1929: reclaim tactical AI lane VMs onto the owner thread without advancing lane_collect(), and detached CRC
    // snapshot / conditional commit after atomic disk write.
    void sync_ai_lane();
    CrcRecord snapshot_crc_record() const;
    void commit_saved_crc(CrcRecord rec);
    // The description fields of this session now (name and wall-clock time from the caller; title = the campaign name).
    SaveMeta save_meta(std::string name, int64_t saved_at) const;
    // [port: Gabriel] the playthrough this session's saves belong to (SaveMeta::playthrough / playthrough_started): the
    // host sets a new one for a new game; load_game sets the loaded save's.
    void set_playthrough(std::string id, int64_t started) {
        playthrough_ = std::move(id);
        playthrough_started_ = started;
    }
    const std::string& playthrough() const { return playthrough_; }
    int64_t playthrough_started() const { return playthrough_started_; }
    // The SessionSpec a save was written with (false + *err: no session chunk, not an alamo_game save, bad options).
    // Tests' in-memory skirmish maps (skirmish_map_data) are not saved: the caller sets them again.
    static bool spec_from_save(const SaveFile& save, SessionSpec& out, std::string* err = nullptr);
    // Instead of start(): rebuild + SimHost::load + this session's state. `replay` (optional) = a stream recorded after
    // this save was loaded (or a full stream of the original run, commands/recording.hpp); `record` (optional) records
    // a stream continuing the save. False + *err (the LoadReport line): discard the session.
    bool start_from_save(const SaveFile& save, std::string* err = nullptr, const commands::CommandRecording* replay = nullptr,
                         commands::CommandRecording* record = nullptr);
    // mcx3 t05 (D3): before start_from_save, let a save whose game data differs load anyway (sim::SimHost::
    // set_allow_different_data); loaded_with_different_data(): it did ("loaded with different data": not supported).
    void set_allow_different_data(bool allow) { allow_different_data_ = allow; }
    bool loaded_with_different_data() const { return load_report_.loaded_with_different_data; }
    // Records the drained batches from now on (call before the first tick; a loaded session's stream continues its save).
    void record_to(commands::CommandRecording* rec);
    bool loaded() const { return loaded_; }
    // host presentation state (the App's StoryPresenter, story_present.hpp) carried in the "game" chunk (v2), outside
    // the sim and the CRC. `writer` fills it at each save; with none set the bytes the loaded save carried are written back
    // as they were. take_loaded_presentation(): those bytes, once (nullopt: not loaded, a v1 save, a save written without
    // presentation state, or taken already) - the host then falls back to replaying the lasting rewards.
    void set_presentation_writer(std::function<void(ByteWriter&)> writer) { presentation_writer_ = std::move(writer); }
    std::optional<std::vector<uint8_t>> take_loaded_presentation();
    // #1003 (legacy docs/re/GALACTIC_DIALOGS.md §5.1.1 [H]: the galactic build tab, HUD +0x21ac, is saved with the game and
    // restored): the "game" chunk (v4) carries it, outside the sim and the CRC. `source` reads the HUD's tab at each save
    // (true = the space tab); with none set the loaded value is written back. loaded_build_tab_space(): the loaded save's
    // tab (false, the land tab, for a session that was not loaded).
    void set_build_tab_source(std::function<bool()> source) { build_tab_source_ = std::move(source); }
    bool loaded_build_tab_space() const { return loaded_build_tab_space_; }
    // #1014 (retail saves its cinematic overlay with the game, writer 0x44c120 / reader 0x44b770 [H]): the host's story
    // fade and letterbox bars, a section of the "game" chunk (v5) after the build tab, outside the sim and the CRC.
    // `writer` adds them at each save; with none set the loaded bytes are written back. take_loaded_overlay(): the
    // loaded save's bytes, once (nullopt: none, or taken already).
    void set_overlay_writer(std::function<void(ByteWriter&)> writer) { overlay_writer_ = std::move(writer); }
    std::optional<std::vector<uint8_t>> take_loaded_overlay();
    const commands::SavePoint& load_point() const { return load_point_; }  // {save tick, save digest} of the loaded save
    const sim::LoadReport& load_report() const { return load_report_; }

private:
    const GameData* data_;
    jobs::JobSystem* js_;
    SessionSpec spec_;
#ifdef ALAMO_SIM_HAVE_ANIM
    std::unique_ptr<sim::SimAnimation> anim_;  // before host_: outlives the host's hooks / CRC hashers
#endif
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    sim::GalacticAiWiring galactic_ai_;  // before host_: its "ai.goals" CRC hasher is in the host's registry
#endif
    std::unique_ptr<sim::SimHost> host_;
    std::unique_ptr<sim::CampaignBattles> battles_;  // after host_: destroyed first (clears its hooks)
    sim::PresentationEvents presentation_;  // the last tick's (presentation_events)
    sim::PresentationEvents dropped_presentation_;  // #50 t09: a battle's last events, drained as it was dropped
    bool presentation_on_ = false;
    galactic::GalacticSetup setup_;
    terrain::MapData skirmish_map_;
    int32_t local_player_ = 0;
    bool started_ = false;
    std::array<uint32_t, 2> attract_sides_{};  // attract demo: attacker / defender faction = player index (§6)
    bool replay_ = false, invaded_ = false;
    bool pauses_galaxy() const { return spec_.kind == SessionKind::Campaign && galaxy() && !in_battle(); }
    bool galaxy_held_by_other() const;  // the battle prompt or the linked banner holds the campaign's pause counter
    void pause_galaxy(bool pause, bool story);
    struct {
        bool stopped = false, pending = false;  // no ticks; the request whose command has not run yet
        bool galaxy = false;                    // the player holds one level of the galaxy's pause counter
        bool galaxy_wanted = false;             // the last request; its command takes effect with the next tick
    } pause_;
    uint64_t pause_events_ = 0;
    bool fleet_cohesion_ = false;       // [port] fleet cohesion preference of the local player
    bool fleet_cohesion_sent_ = false;  // a cohesion command is in flight (cleared when port_event applies it)
    bool choice_sent_ = false;  // a battle choice is in flight for the pending conflict
    bool banner_sent_ = false;  // the linked banner's Begin is in flight (cleared once the banner is down)
    PortEventStats port_stats_;
    bool apply_cheat(std::span<const uint8_t> payload);
    commands::RejectReason port_event(uint8_t player, const commands::EventData& ev);
    void land_skirmish_invade();
    // P4 host: galactic special events (presentation tap) and the open dialog.
    void tap_events(bool story_drains);
    void tap_event(const galactic::GalacticSim& gs, const galactic::GalacticEvent& e);
    void publish_diagnostics(uint64_t previous_mode = 0) const;
    void after_tick(uint64_t previous_mode);
    void collect_presentation();  // ref2 t02
    // OI host: after-T9 hook (rate lock -> pacing + parity) and its state.
    void after_story(sim::SimHost& h);
    std::function<bool()> rate_lock_source_;
    bool rate_lock_ = false;
    bool pres_lock_ = false;  // refixf t05 (pacing only)
    uint64_t rate_lock_ticks_ = 0;
    size_t events_seen_ = 0;  // GalacticSim::events() already tapped
    std::vector<galactic::GalacticEvent> special_events_;
    std::vector<galactic::GalacticEvent> announce_events_;  // ui4 t08
    SpecialDialog dialog_;
    bool dialog_open_ = false;
    std::vector<galactic::NeutralizeCandidate> neutralize_rows_;  // #71 t08: the Neutralize_Hero panel's candidates
    // The local player's special dialog `kind` from event `e` (planet, hero = e.object, this frame); false for a bad planet.
    bool open_dialog(const galactic::GalacticSim& gs, const galactic::GalacticEvent& e, uint32_t kind);
    SpecialStats special_stats_;
    bool submit_special(commands::EventData ev);
    uint64_t ticks_ = 0;
    BattleOrderStats order_stats_;
    ScriptCinematics cinematics_;  // mcx6 t05
    // N1 / t09 save / load.
    bool loading_ = false;  // start() runs for start_from_save (no skirmish opening order)
    // a skirmish started on its map (not the attract demo, not the tests' skirmish_hop)
    bool skirmish_map_battle() const { return spec_.kind == SessionKind::Skirmish && !spec_.attract && !spec_.skirmish_hop; }
    bool loaded_ = false;
    std::string map_planet_;            // skirmish_map_planet()
    std::string playthrough_;          // [port: Gabriel] presentation only, never read by the sim
    int64_t playthrough_started_ = 0;
    commands::SavePoint load_point_;
    sim::LoadReport load_report_;
    bool allow_different_data_ = false;  // mcx3 t05
    std::vector<std::string> ai_types_;  // per player: the galactic AI type ("" = none), for the descriptor
    // gai1 t06: per player, the AIPlayerType start() took the difficulty row from ("" = the fixed names; difficulty_row).
    // Unlike ai_types_ it stays when the galactic AI world does not start: the rows were set before it.
    std::vector<std::string> difficulty_types_;
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    // the battles' tactical AI setup (shared with CampaignBattleOptions::tactical_ai; null without a tactical AI)
    std::shared_ptr<sim::TacticalAiSetup> tactical_setup_;
#endif
    void apply_ai_difficulty(int32_t difficulty);  // the kAiDifficultySubtype command's effect
    uint64_t submits_ = 0;               // commands submitted (check_save's cache key with the host frame)
    std::optional<SaveFile> save_cache_;
    std::string save_refusal_;           // check_save()'s cached answer when it refused
    bool save_checked_ = false;
    uint64_t save_check_frame_ = 0, save_check_submits_ = 0;
    void describe_session();             // SimHost::set_session (end of start())
    std::function<void(ByteWriter&)> presentation_writer_;  // ref4 t01
    std::vector<uint8_t> loaded_presentation_;               // the loaded save's presentation bytes
    bool presentation_taken_ = false;
    std::function<bool()> build_tab_source_;  // #1003
    std::function<bool(std::string_view, std::string&)> story_text_lookup_;  // set_story_text_lookup
    bool loaded_build_tab_space_ = false;     // #1003: the loaded save's galactic build tab
    std::function<void(ByteWriter&)> overlay_writer_;  // #1014
    std::vector<uint8_t> loaded_overlay_;               // #1014: the loaded save's story fade / bars bytes
    bool overlay_taken_ = false;
    void write_game_state(ByteWriter& w) const;
    bool read_game_state(ByteReader& r);
    void sync_rate_lock(sim::SimHost& h);  // the cinematic rate lock -> pacing + parity, from the current story state
    void check_live_read() const;
};

// Wire the host before starting a fresh game or resuming an already loaded one.
// A replay has already been installed by load_game. Keep its stream for the CRC check.
bool enter_game_session(GameSession& session, commands::CommandRecording& recording, const commands::CommandRecording* replay,
                        std::function<bool(std::string_view, std::string&)> lookup, std::vector<std::string>& diagnostics);

// ---- N1 / t09: the menus' save / load paths (alamo_game's Save / Load dialogs and the save tests use these) ----
// check_save -> save(save_meta(name, saved_at), title shown instead of the campaign name when non-empty) ->
// write_save_file(save_path(dir, name)) (overwrites) -> save_written (the CRC record). False + *err (check_save's reason or the write error);
// *path_out = the file written.
bool save_game(GameSession& session, const std::string& dir, std::string_view name, const std::string& title, int64_t saved_at,
               std::string* path_out = nullptr, std::string* err = nullptr);
// read_save_file(path) (UTF-8, save_games.hpp) -> spec_from_save -> a new GameSession -> start_from_save (replay / record as there). Null +
// *err when the file is not a save of this game, belongs to other game data / options (SessionDescriptor::mismatch) or a
// chunk does not load; the half-loaded session is discarded. `file_out` (optional) gets the save read.
// mcx3 t05 (D3): `allow_different_data` loads a save whose game data differs anyway (GameSession::
// set_allow_different_data); refused without it, *different_data (optional) says the refusal was only that, and *err is
// SessionDescriptor::data_change (the mods and both versions).
std::unique_ptr<GameSession> load_game(const GameData& data, jobs::JobSystem& js, const std::string& path, std::string* err = nullptr,
                                       const commands::CommandRecording* replay = nullptr, commands::CommandRecording* record = nullptr,
                                       SaveFile* file_out = nullptr, bool allow_different_data = false,
                                       bool* different_data = nullptr, StoryTextLookup story_text = {});
// the save descriptor's mods of a stack (GameData::mods).
std::vector<sim::SaveMod> save_mods(const std::vector<vfs::ModDescriptor>& mods);
// #1929: patch the presentation / build-tab / overlay fields of a "game" v5 chunk while preserving all sim fields.
bool patch_game_chunk_presentation(SaveFile& sf, const std::vector<uint8_t>* presentation,
                                      std::optional<bool> build_tab_space, const std::vector<uint8_t>* overlay,
                                      std::string* err = nullptr);

}  // namespace alamo::game
