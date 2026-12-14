#include "alamo/game/game_session.hpp"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <span>
#include <string_view>

#include "alamo/commands/fleet_group.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/game/battle_orders.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/l1_loaders.hpp"  // skirmish_option_defaults
#include "alamo/sim/save_session.hpp"
#include "alamo/sim/session_assembly.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/vfs/vfs.hpp"  // map candidates per layer
#ifdef ALAMO_GAME_HAVE_AUDIO
#include "alamo/audio/decode.hpp"  // #655 speech_frames_fn
#endif
#ifdef ALAMO_GAME_HAVE_UI
#include "alamo/ui/gui_menus.hpp"  // kAutoResolveNever
#include "alamo/ui/orders.hpp"  // pause_event / read_pause_event
#endif
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
#include "alamo/ai/galactic_ai.hpp"
#endif
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/story_session.hpp"
#if defined(ALAMO_LUA_PLAYERS)
#include "alamo/lua/players.hpp"  // q6: the story player world's perception source
#endif
#endif

namespace alamo::game {

int32_t custom_tech_offset(const galactic::GalacticRules& rules, uint32_t faction) {
    return faction < rules.factions.size() && rules.factions[faction].displayed_tech_level_adjustment != 0 ? -1 : 0;
}

GameSession::GameSession(const GameData& data, jobs::JobSystem& js, SessionSpec spec) : data_(&data), js_(&js), spec_(std::move(spec)) {}

GameSession::~GameSession() {
    // The galactic AI lets go of the story's player world first; then CampaignBattles (it clears its host hooks), the
    // host (its controllers and CRC hashers reference the AI and the animation), then the AI and the animation.
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    if (galactic_ai_) {
        galactic_ai_->attach_story_world(nullptr);
        galactic_ai_->attach_story(nullptr, nullptr);
    }
#endif
    battles_.reset();
    host_.reset();
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    galactic_ai_.reset();
#endif
}

bool GameSession::galactic_ai_running() const {
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    return galactic_ai_.world() != nullptr;
#else
    return false;
#endif
}

uint64_t GameSession::galactic_ai_orders() const {
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    return galactic_ai_ ? galactic_ai_->orders_issued() : 0;
#else
    return 0;
#endif
}

const galactic::GalacticSim* GameSession::galaxy() const {
    if (!host_) return nullptr;
    const sim::GameModeManager& m = host_->modes();
    if (m.empty()) return nullptr;
    const auto* g = dynamic_cast<const sim::GalacticMode*>(&m.at(m.depth() - 1));
    return g ? g->sim() : nullptr;
}

// binding-consumer: GameObjectWrapper.In_End_Cinematic (the cleanup's exemption, obj +0x3c9: the sim binding skips a marked
// object, so end_cinematic_hidden leaves it drawn)
bool GameSession::script_hidden(objects::ObjectId id) const {
    if (battles_ && (battles_->script_hidden(id) || battles_->end_cinematic_hidden(id))) return true;  // cleanup
    const sim::TacticalBattle* b = battle();
    return b && cinematics_.hidden(id, b->frame());  // a cinematic arrival before it shows
}

bool GameSession::take_reveal_sfx() {
    if (!host_) return false;
    sim::GameModeManager& m = host_->modes();
    for (size_t i = 0; i < m.depth(); ++i)
        if (auto* g = dynamic_cast<sim::GalacticMode*>(&m.at(i)); g && g->sim()) return g->sim()->consume_reveal_sfx();
    return false;
}

bool GameSession::move_target_revealed(uint32_t planet_id) const {
    const galactic::GalacticSim* g = galaxy();
    if (!g || g->local_player() == galactic::kNoPlayer) return true;
    const objects::ObjectStore& st = g->store();
    for (PlanetIndex p = 0; p < g->planets().size(); ++p) {
        const galactic::PlanetState& ps = g->planets()[p];
        if (ps.is_planet && st.exists(ps.object) && static_cast<uint32_t>(st.id(ps.object)) == planet_id) return g->planet_revealed_raw(p);
    }
    return true;
}

bool GameSession::skirmish_over() const {
    return spec_.kind == SessionKind::Skirmish && battles_ && battles_->battles_fought() > 0 && !battles_->battle();
}

bool GameSession::start(std::vector<std::string>* diag, const commands::CommandRecording* replay, commands::CommandRecording* record) {
    auto fail = [&](const std::string& m) {
        if (diag) diag->push_back(m);
        return false;
    };
    if (started_) return fail("session already started");
    const GameData& d = *data_;
    // 1. The galaxy.
    if (spec_.kind == SessionKind::Campaign) {
        galactic::CampaignOptions co;
        co.human_faction = spec_.faction;
        // the setup's row for every AI player, by the fixed name: the galaxy setup knows no AIPlayerType. A player that
        // gets one below (the galactic AI) takes its type's row instead (difficulty_row).
        co.ai_difficulty = difficulty_name(spec_.difficulty);
        setup_ = galactic::build_campaign_setup(d.db, d.rules, spec_.campaign, co, diag);
        if (spec_.game_options)  // the advanced options replace the campaign's starting credits and tech levels
            for (galactic::PlayerSetup& p : setup_.players) {
                if (!p.named) continue;
                p.credits = static_cast<float>(std::max(0, spec_.start_credits));
                // mcx5 t03 (MCX5_RE_ANSWERS Q3.1, 0x292590 / setter 0x288980 [H]): the start tech goes through the
                // setter first, so it is clamped to [0, the max before this write]: the custom path replaces the default
                // one, so that is the player ctor's 5, not the campaign's Max_Tech_Level. The max is then written
                // unclamped. The range is the dialog's (campaign Min / Max_Custom_Tech_Level, data); no clamp to it
                // here. Both values get a = -1 when the player's faction has a non-zero
                // Displayed_Tech_Level_Adjustment (+0x2FB0), else 0.
                constexpr int32_t kPlayerCtorMaxTech = 5;  // limit: retail MCX5_RE_ANSWERS Q3.1 (0x27e04a)
                const int32_t a = custom_tech_offset(d.rules, p.faction);
                p.tech_level = std::clamp(spec_.start_tech + a, 0, kPlayerCtorMaxTech);
                p.max_tech_level = spec_.max_tech + a;
            }
        if (setup_.map.planets.size() == 0) return fail("campaign '" + spec_.campaign + "' has no planets");
        // mcx1 t08 (MCX1_RE_ANSWERS Q6.2): the original reads the neutral player without a null check when it creates the
        // galaxy, so a campaign start with no Is_Neutral faction crashes there; the port starts it (unowned planets have
        // no owner player) and says so.
        if (d.rules.neutral_faction() == galactic::kNoIndex && diag)
            diag->push_back("campaign '" + spec_.campaign +
                            "': no faction has Is_Neutral (the original game crashes starting this campaign)");
    } else {
        std::string err;
        if (spec_.skirmish_map_data) skirmish_map_ = *spec_.skirmish_map_data;
        else if (!terrain::load_map(*d.files, spec_.skirmish_map, skirmish_map_, &err))
            return fail("skirmish map " + spec_.skirmish_map + ": " + err);
        spec_.skirmish.land = !skirmish_map_.is_space();  // the map decides: space battle or land invasion
        map_planet_ = skirmish_map_.info.present ? skirmish_map_.info.planet_name : std::string();  // #1055: mini 09
        SkirmishSetup sk = spec_.skirmish;
        // a slot faction the data does not have falls back to the first playable one (resolve_skirmish_factions).
        if (diag) {
            const SkirmishSetup resolved = resolve_skirmish_factions(d.rules, sk);
            const auto report = [&](const std::string& asked, const std::string& used, const char* slot) {
                if (!asked.empty() && d.rules.find_faction(asked) == galactic::kNoIndex)
                    diag->push_back(std::string("skirmish: ") + slot + " faction '" + asked + "' is not in the data; using '" +
                                    used + "'");
            };
            report(sk.human_faction, resolved.human_faction, "human");
            report(sk.ai_faction, resolved.ai_faction, "AI");
            for (size_t k = 0; k < sk.extra_slots.size() && k < resolved.extra_slots.size(); ++k)
                report(sk.extra_slots[k].faction, resolved.extra_slots[k].faction, ("slot " + std::to_string(k + 2)).c_str());
        }
        // modc t19 [port]: the galaxy's planet is the map's own planet type when the data has it and it forbids no unit,
        // else the first such PLANET type (skirmish_galaxy_planet); never a planet by name.
        if (sk.planet_type.empty())
            if (const uint32_t pt = skirmish_galaxy_planet(d.rules, spec_.skirmish_map, sk.land, map_planet_); pt != galactic::kNoIndex)
                sk.planet_type = d.rules.types[pt].name;
        sk.no_forces = spec_.attract;  // the demo's forces are cleared below; a mod faction without a fleet must not fail it
        sk.empty_slots_ok = skirmish_map_battle();  // a slot may start with nothing (no opening hop needs a fleet)
        if (!make_skirmish_galaxy(d, sk, setup_, &err)) return fail(err);
        if (skirmish_map_battle()) {
            // the options (unset = the MP_Default_* values); SKIRMISH_SETUP §2 step 3: every player starts with the
            // option credits (the battle sets them again when it starts, after the scaffold galaxy's first income).
            if (!spec_.skirmish_options.set) {
                spec_.skirmish_options = sim::skirmish_option_defaults(d.db.constants());
            } else {  // a chosen / loaded option set still takes the kinds' default conditions from GameConstants
                const sim::BattleConfig::SkirmishOptions def = sim::skirmish_option_defaults(d.db.constants());
                spec_.skirmish_options.land_default_win = def.land_default_win;
                spec_.skirmish_options.space_default_win = def.space_default_win;
            }
            for (galactic::PlayerSetup& p : setup_.players) p.credits = static_cast<float>(std::max(0, spec_.skirmish_options.credits));
        }
        // GALAXY_MAP_PRESENTATION §6: the attract demo is a plain tactical battle on the map. The map's object owners
        // are player indices in faction order (Factions.xml then Expansion_Factions.xml: Rebel 0, Empire 1, ..., Neutral 3,
        // Underworld 6), so every faction becomes the player of its index; AI on the Rebel and Underworld players (0x22f10's
        // players 0 and 6), no human (player 0 stays the viewpoint), no starting forces: every unit comes from the map. The
        // skirmish galaxy is scaffolding only (no hop, no conflict): the battle starts directly (start_map_battle).
        if (spec_.attract) {
            // by index as 0x22f10 does (players 0 and 6 = faction indices 0 and 6; FoC: Rebel, Underworld), not
            // by name. [port] data with fewer than 7 factions (synthetic tests): the skirmish's two slot factions.
            if (d.rules.factions.size() > 6) {
                attract_sides_ = {0, 6};
            } else {
                const SkirmishSetup slots = resolve_skirmish_factions(d.rules, spec_.skirmish);
                attract_sides_ = {d.rules.find_faction(slots.human_faction), d.rules.find_faction(slots.ai_faction)};
            }
            setup_.players.clear();
            for (uint32_t f = 0; f < d.rules.factions.size(); ++f) {
                galactic::PlayerSetup ps;
                ps.faction = f;
                ps.ai = f == attract_sides_[0] || f == attract_sides_[1];
                setup_.players.push_back(ps);
            }
            setup_.forces.clear();
            setup_.leaning.clear();
        }
    }
    // A2: every non-human playable faction with an AIPlayerType becomes an AI player (difficulty from the menu).
    bool use_ai = false;
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    ai::GalacticAiConfig gcfg;
    if (spec_.galactic_ai && d.ai && !spec_.attract) {  // OI host: the attract demo's galaxy only stages the battle
        gcfg.difficulties = d.ai->difficulties;
        gcfg.contrast = &d.crules.contrast;
        gcfg.story_campaign = spec_.kind == SessionKind::Campaign && spec_.story;
        // mcx8 t07 Game.InterventionsEnabled (AI_GALACTIC_TOKENS §4): the advanced game options set the "options changed"
        // settings flag; with random events off the token is 0.0 and Disable_Interventions_Template turns interventions off.
        gcfg.interventions_enabled = spec_.interventions_enabled();
        gcfg.ai_uses_fog_galactic = d.db.constants().shared.ai_uses_fog_of_war_galactic.value_or(gcfg.ai_uses_fog_galactic);  // GameConstants::shared (shipped False)
        // the type from the data (resolve_ai_type): campaigns read the campaign's AI_Player_Control pairs, a
        // skirmish gives only its AI slot (ps.ai) the faction's Basic_AI (SKIRMISH_SETUP §2.1). Base FoC too.
        const std::vector<std::string>* control = nullptr;
        if (spec_.kind == SessionKind::Campaign)
            if (const data::CampaignDef* c = d.db.find_campaign(spec_.campaign)) {
                control = &c->ai_player_control;
                // #244: the campaign's Markup_Filename "Faction, File" pairs feed the AI's Hints.X tokens
                for (const std::string_view v : c->raw_values("Markup_Filename")) gcfg.markup_files.emplace_back(v);
            }
        const std::vector<std::string> no_pairs;
        if (spec_.kind == SessionKind::Campaign && !control) control = &no_pairs;
        for (size_t p = 0; p < setup_.players.size(); ++p) {
            galactic::PlayerSetup& ps = setup_.players[p];
            if (ps.human || ps.faction >= d.rules.factions.size() || d.rules.factions[ps.faction].is_neutral) continue;
            if (spec_.kind == SessionKind::Skirmish && !ps.ai) continue;
            const std::string type = resolve_ai_type(d.rules.factions[ps.faction].name, d.basic_ai, control, &d.ai->defs);
            if (type.empty()) continue;
            ps.ai = true;
            // skm2 t02 (SKIRMISH_SETUP §1): a skirmish slot plays at its own difficulty (slot +0x158 -> player +0x3bc).
            const int32_t pd = ai_difficulty_of(static_cast<int32_t>(p));
            // gai1 t06 (legacy docs/re/AI_GALACTIC.md §1.2, GetAdj 0x4b0500): the row is the type's Difficulty_Adjustments
            // entry, as the galactic and tactical AIs read it (FoC: Easy / Normal / Hard_Default, the fixed names).
            const ai::AiPlayerTypeDef* def = d.ai->defs.find_player(type);
            ps.difficulty = difficulty_row(d.rules, def ? &def->difficulty : nullptr, pd);
            gcfg.players.push_back({static_cast<int32_t>(p), type, pd});
            ai_types_.resize(setup_.players.size());
            ai_types_[p] = type;
            difficulty_types_.resize(setup_.players.size());
            difficulty_types_[p] = type;
        }
        use_ai = !gcfg.players.empty();
    }
#endif
    local_player_ = 0;
    for (size_t p = 0; p < setup_.players.size(); ++p)
        if (setup_.players[p].human) {
            local_player_ = static_cast<int32_t>(p);
            break;
        }
    // 2.-6. The session (sim::assemble_session, the order alamo_headless's runners share): the host, the galaxy, the
    // battles glue, the story, the galactic AI. A replay rebuilds the pipeline and takes the recorded seed before the
    // session starts.
    sim::SessionOptions so;
    so.config.seed = spec_.seed;
    so.config.players = sim::session_players(setup_.players.size());
    // q6 (legacy docs/re/OBJECT_SCRIPTS.md "Port status"): game-object Lua scripts, in every session that has the game's files
    // (vanilla, mods and the attract demo alike). q6 t23 (2026-11-13): the retail probe (legacy docs/re/Q6_T15_RETAIL_RUN.md row 2b)
    // showed vanilla objects run their Lua_Script, so the 2026-11-04 interim rule (on only with a mod layer) is gone.
    so.config.object_scripts = d.files != nullptr;
    if (so.config.object_scripts) so.object_script_files = d.files.get();
    // the GameScoring script, re-created by every new session before the players and plots (legacy docs/re/GAME_SCORING.md).
    if (const auto scoring = d.db.constants().get("Game_Scoring_Script_Name")) {
        so.scoring_files = d.files.get();
        so.scoring_script = std::string(*scoring);
    }
    // 5. Story (campaigns with plots): StorySession at T9, after the battles glue and its hooks; its AI requests reach the
    // galactic AI (attached in 6). A2i t01 (legacy docs/re/A2I_T01_FRAME_ORDER.md §6): started BEFORE the galactic AI, as
    // alamo_headless does. start_story ends with the load-time STORY_TECH_LEVEL pass, whose hero spawns (HotM: the Accuser,
    // Home_One, ...) must be starting units for the AI: GalacticAiWorld::start takes the players' units present then as
    // known (no On_Unit_Added at its first service).
#ifdef ALAMO_SIM_HAVE_STORY
    so.story = spec_.kind == SessionKind::Campaign && spec_.story && sim::SimHost::story_supported();
#endif
    so.story_before_battles = false;
    so.story_required = false;  // a campaign without plots (or whose story does not start) runs without one
#ifdef ALAMO_SIM_HAVE_ANIM
    so.animation = spec_.animation;
    so.animation_crc = false;
#endif
    // 3. Battles: human conflicts fought as tactical battles, AI-vs-AI auto-resolved.
    sim::CampaignBattleOptions& bo = so.battle;
    bo.conflict.human_choice = galactic::BattleChoice::Fight;  // without ask_battle_choice: every human conflict is fought
    bo.conflict.fight_ai_battles = spec_.attract;  // OI host: the attract demo's AI-vs-AI battle is fought
    // #472: the advanced options' auto-resolve "never" (1) skips the overrun check.
    bo.conflict.overrun_check = !(spec_.game_options && spec_.auto_resolve_option == ui::kAutoResolveNever);
    bo.battle.max_frames = spec_.battle_max_frames;
    bo.fleet_groups = spec_.fleet_groups;  // [port] fleet groups (off = retail)
    bo.battle.end_hold_frames = spec_.battle_end_hold_frames;
    bo.battle.order_interval = spec_.battle_order_interval;
    bo.battle.skirmish = spec_.kind == SessionKind::Skirmish;  // SpecialWeaponsAllowed ANDs the hard-point flag
    // the skirmish map rules and the game options (start_map_battle sets map_battle).
    bo.battle.skirmish_map = skirmish_map_battle();
    if (skirmish_map_battle()) {
        bo.battle.skirmish_options = spec_.skirmish_options;
        // every slot (slot k = player k) with its team (SKIRMISH_SETUP §1: team +0x54 = slot +0x98).
        for (int32_t k = 0; k < skirmish_slot_count(spec_.skirmish); ++k)
            bo.battle.skirmish_slots.push_back({k, skirmish_slot_team(spec_.skirmish, k)});
        // The team game (SKIRMISH_SETUP §2 step 1: record +0xb5 = the map's "has start positions" mini 0x12, CU8F_T03_T05_RE
        // §1.2 [M: that the lobby copies the map's byte]): team relations and TEAM_tt spawn markers; else the faction rules.
        bo.battle.skirmish_team_game = skirmish_map_.info.flag_12 != 0;
    }
    // the Capture Control Points game type (land maps only; SKIRMISH_SETUP §4.2).
    bo.battle.control_point_domination = spec_.kind == SessionKind::Skirmish && spec_.skirmish.land && spec_.skirmish.control_points;
    // the battles read the same settings flags as the galactic AI (AI_GALACTIC_TOKENS §4). [port] a skirmish has
    // no advanced campaign options, so 1.0 there (whether the skirmish options dialog sets flag 0x20 is not traced).
    bo.battle.interventions_enabled = spec_.interventions_enabled();
    bo.battle.skip_human_units = true;  // the human's units take orders only from commands (stand-ins skip them)
    bo.battle.settings = d.battle_settings;  // #1515: the host's (alamo_game's live-play modes)
#ifdef ALAMO_GAME_HAVE_AUDIO
    // #655: the hero clash conversation lines hold for their speech samples' length (alamo_headless passes the same)
    sim::load_tactical_systems(*d.files, d.rules, &d.db.constants(), bo, audio::speech_frames_fn(*d.files));
#else
    sim::load_tactical_systems(*d.files, d.rules, &d.db.constants(), bo);  // Int-final: weather, retreat, strikes data
#endif
    if (d.vfs) {
        // the random map picker's candidate table (CU8F_T03_T05_RE §1.1), built on the first pick [port].
        bo.map_candidate_source = sim::map_candidate_source(*d.files, [v = d.vfs](std::string_view g, bool mod) {
            return v->list(g, mod ? vfs::Vfs::kLayerMod : vfs::Vfs::kLayerBase | vfs::Vfs::kLayerMeg);
        });
    }
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (spec_.tactical_ai && d.ai && d.ai->tactical) {
        auto ts = std::make_shared<sim::TacticalAiSetup>(*d.ai->tactical);
        ts->difficulty = std::clamp(spec_.difficulty, 0, 2);
        if (spec_.kind == SessionKind::Skirmish)  // each slot's own difficulty
            for (int32_t k = 0; k < skirmish_slot_count(spec_.skirmish); ++k) ts->player_difficulty.push_back(ai_difficulty_of(k));
        tactical_setup_ = ts;  // a live difficulty change updates it for later battles
        so.tactical_ai = std::move(ts);
    }
#endif
    // #50 t09: the battle's last tick's presentation events, before CampaignBattles drops it (collect_presentation).
    bo.battle_dropping = [this](sim::TacticalBattle& b) {
        if (presentation_on_) b.records().drain_presentation(dropped_presentation_);
    };
    if (spec_.kind == SessionKind::Skirmish) {
        const terrain::MapData* mp = &skirmish_map_;
        so.map_loader = [mp](const std::string&, terrain::MapData& m) {
            m = *mp;
            return true;
        };
    } else {
        so.map_loader = sim::CampaignBattles::file_map_loader(*d.files);
    }
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    // the galactic AI's battle hooks (land-battle budget, survival learning, the galactic resolver); without a galactic AI
    // (CampaignAggressor / AI data missing) they do nothing. 6. AI players: A2's galactic AI (T7, player index order),
    // started last; without it the S10 stand-in (campaign only).
    so.galactic_resolver = true;
    so.galactic_ai = use_ai;
    if (use_ai) {
        sim::GalacticAiStart& ga = so.galactic_ai_start;
        ga.types = &d.types;
        ga.files = d.files.get();
        ga.defs = &d.ai->defs;
        ga.equations = &d.ai->equations;
        ga.type_info = &d.ai->type_info;
        ga.plan_files = &d.ai->plan_files;
        ga.config = std::move(gcfg);
        // q6: every player but the human and the neutral player gets the T7 controller, because the story reward
        // SWITCH_CONTROL (below) can give a player an AI later; a player without an AI does nothing there (as before:
        // no update_player call for it).
        for (size_t pi = 0; pi < setup_.players.size(); ++pi)
            if (!setup_.players[pi].human) ga.controlled_players.push_back(static_cast<int32_t>(pi));
        ga.skip_neutral_player = true;
        ga.attach_story_world = true;  // story Find_Path, the story's AI requests
        ga.story_perception = true;    // as in alamo_headless (Thrawn's Revenge's VictoryHandler / StoryUtil)
        ga.save_participant = true;    // N1 / t09: the "ai" chunk, as alamo_headless save_run registers it
    }
#endif
    sim::SessionHooks hooks;
    hooks.after_host = [&](sim::SimHost& host) {
        // ref5 t04 (MCX8_BINDINGS_OBJECTS §"Ship names"): GameConstants ShipNameTextFiles, read through the session's files;
        // the attract demo names nothing.
        if (const auto ship_lists = d.db.constants().get("ShipNameTextFiles"); ship_lists && d.files && !spec_.attract) {
            auto names = std::make_unique<sim::ShipNames>();
            const FileProvider* fp = d.files.get();
            names->load(*ship_lists, d.types,
                        [fp](const std::string& name) -> std::optional<std::vector<uint8_t>> {
                            std::vector<uint8_t> bytes;
                            if (!fp->read(name, bytes)) return std::nullopt;
                            return bytes;
                        },
                        diag);
            host.set_ship_names(std::move(names));
        }
        if (replay) host.replay_from(replay);
    };
    hooks.after_galactic = [](sim::SimHost&, galactic::GalacticSim& g) {
        g.set_emit_events(true);
        return true;
    };
    hooks.after_attach = [this](sim::SimHost& host, sim::CampaignBattles& battles) {
        // The pending-battle choice: the conflict waits in Vote until the battle_choice_event drains (replays: the recorded
        // event does the same at the same tick).
        if (spec_.ask_battle_choice) battles.conflicts().decide = [](const galactic::ConflictInfo&) { return galactic::BattleChoice::Pending; };
        // 4. Human orders into the running battle (P host hook in SimHost::apply).
        host.set_order_hook([this](sim::SimHost& h, uint8_t player, const commands::EventData& ev, const std::vector<objects::ObjectId>& sel) {
            return route_battle_order(*battles_, h, player, ev, sel, &order_stats_);
        });
        // Pause / resume (docs/DECISIONS.md "Camera and controls"): a port-only command; a drained pause stops the host from
        // ticking (replays tick through it: a pause changes when ticks run, never what they compute).
        host.set_port_event_hook([this](sim::SimHost&, uint8_t player, const commands::EventData& ev) { return port_event(player, ev); });
        // P4 host: the galactic special events (dialogs, SFX) are tapped before the story drains the stream at T9.
        host.set_before_story_hook([this](sim::SimHost& h) { tap_events(h.story() != nullptr); });
        // OI host: the Lua presentation's cinematic rate lock -> pacing + parity, right after T9 (see cinematic_rate_lock()).
        host.set_after_story_hook([this](sim::SimHost& h) { after_story(h); });
    };
    hooks.story = [&](galactic::GalacticSim& g, sim::StoryStart& st) {
        const data::CampaignDef* camp = d.db.find_campaign(spec_.campaign);
        if (!camp) return false;
        st.plot_sets = sim::campaign_plot_sets(*camp, g);
        return !st.plot_sets.empty();
    };
    hooks.after_story = [this](sim::SimHost& host) {
        // OI host: events raised inside T9 (Lua Activate_Ability, story rewards) reach the presentation tap
        // from the story's later drain rounds (round 0 = what the before-story tap already saw).
        host.story()->set_drain_tap([this](int round, const std::vector<galactic::GalacticEvent>& evs) {
            const galactic::GalacticSim* g = round > 0 ? galaxy() : nullptr;
            if (g)
                for (const galactic::GalacticEvent& e : evs) tap_event(*g, e);
        });
    };
    sim::SessionParts parts;
    parts.host = &host_;
    parts.battles = &battles_;
#ifdef ALAMO_SIM_HAVE_ANIM
    parts.animation = &anim_;
#endif
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    parts.galactic_ai = &galactic_ai_;
#endif
    sim::SessionInputs in;
    in.types = &d.types;
    in.js = js_;
    in.rules = &d.rules;
    in.setup = &setup_;
    in.crules = &d.crules;
    in.catalog = d.catalog.get();
    in.files = d.files.get();
    const sim::SessionResult sr = sim::assemble_session(parts, in, so, hooks, diag);
    if (sr.failed == sim::SessionResult::Failed::Galactic) return fail("galactic session did not start");
    if (sr.failed == sim::SessionResult::Failed::Battles) return fail("battles: attach failed");
    galactic::GalacticSim* gs = sr.gs;
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    if (sr.failed == sim::SessionResult::Failed::GalacticAi) {
        if (diag)
            for (size_t k = sr.failed_diag_first; k < diag->size(); ++k) (*diag)[k] = "galactic AI: " + (*diag)[k];
        galactic_ai_.reset();
        use_ai = false;
        ai_types_.clear();
    } else if (use_ai) {
        // q6: story reward SWITCH_CONTROL (legacy docs/re/AI_GALACTIC.md §1.2: Player::Set_AI_Type, then the difficulty) -> the
        // galactic AI, while the reward applies in T9: the new AI takes its first service at the next T7. Difficulty =
        // the session's [M: the original reads the session difficulty global]; the human keeps its control [port].
        host_->set_story_text_lookup(story_text_lookup_);  // Lua Add_Dialog_Text lines read the game's text
        host_->set_switch_control_hook([this](const sim::StorySwitchControl& sw) {
            if (!galactic_ai_ || sw.player < 0 || static_cast<size_t>(sw.player) >= setup_.players.size()) return;
            if (setup_.players[static_cast<size_t>(sw.player)].human) return;
            galactic_ai_->set_ai_type(sw.player, sw.ai_type, std::clamp(spec_.difficulty, 0, 2));
        });
    }
#endif
    if (!use_ai && spec_.kind == SessionKind::Campaign && spec_.aggressor_period > 0)
        for (size_t p = 0; p < gs->players().size() && p < host_->players(); ++p) {
            const galactic::PlayerState& ps = gs->players()[p];
            if (ps.human || static_cast<int32_t>(p) == gs->neutral_player()) continue;
            host_->set_controller(static_cast<uint8_t>(p), sim::CampaignAggressor{spec_.aggressor_period});
        }
    if (record) host_->record_to(record);
    replay_ = replay != nullptr;
    // Land skirmish: the human's ground units board its fleet at the start (GalacticSim's direct operation, part of the
    // session setup like the starting forces, so a replay does the same).
    if (spec_.kind == SessionKind::Skirmish && spec_.skirmish.land && !spec_.attract && !skirmish_map_battle()) {
        std::vector<objects::ObjectHandle> ground;
        for (const objects::ObjectHandle u : gs->planets()[kSkirmishHumanPlanet].surface)
            if (gs->store().alive(u) && gs->store().owner(u) == local_player_) ground.push_back(u);
        if (ground.empty() || gs->launch_units(local_player_, kSkirmishHumanPlanet, ground) != commands::RejectReason::None)
            return fail("land skirmish: the human's ground units could not board");
    }
    // GRC 1.1 [port]: the skirmish galaxy is host scaffolding; its opening hop is ordered before the first galactic
    // pre-step, and the human hop gate refuses an unrevealed target - the battle planet is revealed with the setup (as
    // the home planet is), for recorded and replayed sessions alike.
    if (spec_.kind == SessionKind::Skirmish) gs->set_planet_revealed(kSkirmishBattlePlanet, true);
    // the skirmish starts on its map (SKIRMISH_SETUP §2): a direct setup operation like the attract demo's (a
    // replay does the same; a load restores the running battle instead). Slot 0 = the human (player 0, the defender as in
    // alamo_headless), slot 1 = the AI (player 1). Each slot's starting forces - its planet's surface units (land) or its
    // fleets (space) - are the battle's start forces when the starting-units option is on, else the slots start empty.
    if (skirmish_map_battle() && !loading_) {
        galactic::BattleRequest r;
        r.info.kind = spec_.skirmish.land ? galactic::ConflictKind::Land : galactic::ConflictKind::Space;
        r.info.planet = kSkirmishBattlePlanet;
        r.info.defender = 0;
        r.info.attacker = 1;
        r.info.map = r.map = spec_.skirmish_map;
        for (int32_t p = 0; p < skirmish_slot_count(spec_.skirmish); ++p) {  // every slot (slot k = player k)
            galactic::BattleForces f;
            f.player = p;
            const PlanetIndex at = skirmish_slot_planet(p);
            if (spec_.skirmish_options.starting_units) {
                if (spec_.skirmish.land) {
                    for (const objects::ObjectHandle h : gs->planets()[at].surface)
                        if (gs->store().alive(h) && gs->store().owner(h) == p) f.start.push_back(h);
                } else {
                    for (const uint32_t fi : gs->fleets_at(at, p))
                        for (const objects::ObjectHandle h : gs->fleets()[fi].contents) f.start.push_back(h);
                }
            }
            r.forces.push_back(std::move(f));
        }
        if (!battles_->start_map_battle(std::move(r))) return fail("skirmish: map battle on " + spec_.skirmish_map + " refused");
    }
    // 7. Skirmish opening: the human fleet hops to the AI's planet (an ordinary order in the stream). OI host: the attract
    // demo has no human to issue it - the hop is a direct GalacticSim operation of the setup (a replay does the same).
    if (spec_.kind == SessionKind::Skirmish && spec_.attract) {
        galactic::BattleRequest r;
        r.info.kind = spec_.skirmish.land ? galactic::ConflictKind::Land : galactic::ConflictKind::Space;
        r.info.planet = kSkirmishBattlePlanet;
        r.info.attacker = static_cast<int32_t>(attract_sides_[0]);
        r.info.defender = static_cast<int32_t>(attract_sides_[1]);
        r.info.map = r.map = spec_.skirmish_map;
        if (r.info.attacker < 0 || r.info.defender < 0 || r.info.attacker == r.info.defender || !battles_ ||
            !battles_->start_map_battle(std::move(r)))
            return fail("attract demo: map battle on " + spec_.skirmish_map + " refused");
    } else if (spec_.kind == SessionKind::Skirmish && !skirmish_map_battle() && !replay && !loading_) {  // a load: the saved queue holds it
        const std::vector<uint32_t> fleets = gs->fleets_at(kSkirmishHumanPlanet, local_player_);
        const galactic::PlanetState& target = gs->planets()[kSkirmishBattlePlanet];
        if (fleets.empty() || !gs->store().exists(target.object)) return fail("skirmish: human fleet / battle planet missing");
        const auto fleet_id = static_cast<uint32_t>(gs->store().id(gs->fleets()[fleets.front()].object));
        const auto planet_id = static_cast<uint32_t>(gs->store().id(target.object));
        if (!submit(commands::ev::move_object_to_object(fleet_id, planet_id)).ok()) return fail("skirmish: opening order refused");
    }
    // N1 / t09: this session's own chunk (last participant) and the session descriptor.
    sim::SaveParticipant game_part;
    game_part.name = "game";
    game_part.write = [this](ByteWriter& w) { write_game_state(w); };
    game_part.read = [this](ByteReader& r) { return read_game_state(r); };
    host_->add_save_participant(std::move(game_part));
    if (!spec_.attract) describe_session();
    started_ = true;
    return true;
}

bool GameSession::set_paused(bool pause) {
#ifdef ALAMO_GAME_HAVE_UI
    if (!host_ || pause == (paused_ || pause_pending_)) return false;
    set_fast_forward(false);  // OI host: every pause / unpause clears fast mode (legacy docs/re/MAIN_LOOP.md §1.5)
    if (!pause) {
        paused_ = pause_pending_ = false;  // ticks resume now; the resume entry drains on the next tick (stream record)
        return submit(ui::pause_event(false)).ok();
    }
    pause_pending_ = submit(ui::pause_event(true)).ok();
    return pause_pending_;
#else
    (void)pause;
    return false;
#endif
}

std::vector<commands::EventData> GameSession::pending_orders(int32_t player) const {
    std::vector<commands::EventData> out;
    if (!host_ || player < 0) return out;
    for (commands::Command& c : host_->pipeline().scheduler().queued())
        if (c.header.player == static_cast<uint16_t>(player)) out.push_back(std::move(c.payload));
    return out;
}

void GameSession::set_story_text_lookup(std::function<bool(std::string_view id, std::string& out)> fn) {
    story_text_lookup_ = std::move(fn);
    if (host_) host_->set_story_text_lookup(story_text_lookup_);
}

bool GameSession::tick() {
    if (paused_ && !replay_) return false;
    if (!host_ || !host_->tick_once()) return false;
    if (paused_) pause_pending_ = false;
    ++ticks_;
    after_tick();
    return true;
}

// Land skirmish: once the human fleet stopped at the AI's planet, the Invade order (an ordinary recorded command; a
// replay carries it in its stream instead).
void GameSession::land_skirmish_invade() {
    if (invaded_ || replay_ || spec_.kind != SessionKind::Skirmish || !spec_.skirmish.land || skirmish_map_battle()) return;
    const galactic::GalacticSim* gs = galaxy();
    if (!gs || host_->modes().top_tactical()) return;
    bool there = false;
    for (const uint32_t fi : gs->fleets_at(kSkirmishBattlePlanet, local_player_)) there = there || !gs->fleets()[fi].moving;
    if (!there) return;
    commands::EventData ev(commands::EventType::Invade);
    ev.set("planet", static_cast<uint32_t>(gs->store().id(gs->planets()[kSkirmishBattlePlanet].object)));
    invaded_ = submit(std::move(ev)).ok();
}

bool GameSession::loop_iteration(uint32_t now_ms) {
    if (!host_ || (paused_ && !replay_)) return false;
    const bool t = host_->loop_iteration(now_ms);
    if (paused_) pause_pending_ = false;
    if (t) {
        ++ticks_;
        after_tick();
    }
    return t;
}

commands::EventData battle_choice_event(galactic::BattleChoice choice) {
    const auto b = static_cast<uint8_t>(choice);
    return commands::ev::port_extension(kBattleChoiceSubtype, std::span<const uint8_t>(&b, 1));
}

const galactic::ConflictInfo* GameSession::conflict_head() const {
    if (!battles_) return nullptr;
    const galactic::ConflictManager& cm = battles_->conflicts();
    if (!cm.space_queue().empty()) return &cm.space_queue().front();  // [port] space conflicts are serviced first
    if (!cm.land_queue().empty()) return &cm.land_queue().front();
    return nullptr;
}

bool GameSession::local_in_head_conflict() const {
    const galactic::ConflictInfo* c = conflict_head();
    return c && (c->attacker == local_player_ || c->defender == local_player_);
}

bool GameSession::battle_choice_pending() const {
    if (!battles_ || battles_->conflicts().state() != galactic::ConflictState::Vote || choice_sent_) return false;
    return local_in_head_conflict();
}

bool GameSession::choose_battle(galactic::BattleChoice choice) {
    if (!battle_choice_pending()) return false;
    choice_sent_ = submit(battle_choice_event(choice)).ok();
    return choice_sent_;
}

bool GameSession::linked_banner_pending() const { return battles_ && battles_->linked_banner_up() && !banner_sent_; }

const sim::CampaignBattles::LinkedRecord* GameSession::linked_banner_record() const {
    return linked_banner_pending() ? battles_->linked_record() : nullptr;
}

bool GameSession::begin_linked() {
    if (!linked_banner_pending()) return false;
    commands::EventData ev(commands::EventType::ResumeGame);
    ev.set("flag", 0u);  // Begin (CampaignBattles::resume_game -> linked_begin while the banner is up)
    banner_sent_ = submit(std::move(ev)).ok();
    return banner_sent_;
}

bool GameSession::autoresolve_locked(PlanetIndex planet, bool land) const {
    // the head conflict at `planet` takes the banner's whole one-button test (ConflictManager::autoresolve_locked:
    // the story lock, AlwaysBypassAutoResolve, the exclusion list, Prevents_Story_Campaign_Autoresolve).
    if (const galactic::ConflictInfo* c = conflict_head();
        c && c->planet == planet && (c->kind == galactic::ConflictKind::Land) == land)
        return battles_->conflicts().autoresolve_locked(*c);
#ifdef ALAMO_SIM_HAVE_STORY
    if (const sim::StorySession* s = host_ ? host_->story() : nullptr) return s->autoresolve_locked(planet);
#else
    (void)planet;
#endif
    return false;
}

bool GameSession::auto_resolving() const {
    if (!battles_ || battles_->conflicts().state() != galactic::ConflictState::AutoRunning) return false;
    return local_in_head_conflict();
}

// --- P4 host: the retreat dialog's Autoresolve, through the command stream (recorded, replayed, drained at the command
// phase like battle_choice_event) ---

commands::EventData tactical_auto_resolve_event() {
    const uint8_t b = 1;
    return commands::ev::port_extension(kTacticalAutoResolveSubtype, std::span<const uint8_t>(&b, 1));
}
bool GameSession::auto_resolve_battle() { return host_ && submit(tactical_auto_resolve_event()).ok(); }

// [port: Gabriel 2026-11-13] fleet cohesion: the preference, and the command for the running battle (none: after_tick
// sends it when a battle starts).
namespace {
commands::EventData fleet_cohesion_event(bool tight) {
    const uint8_t b = tight ? 1 : 0;
    return commands::ev::port_extension(commands::kPortFleetCohesionSubtype, std::span<const uint8_t>(&b, 1));
}
}  // namespace
commands::EventData ai_difficulty_event(int32_t difficulty) {
    const auto b = static_cast<uint8_t>(std::clamp(difficulty, 0, 2));
    return commands::ev::port_extension(kAiDifficultySubtype, std::span<const uint8_t>(&b, 1));
}

bool GameSession::set_ai_difficulty(int32_t difficulty) { return host_ && !replay_ && submit(ai_difficulty_event(difficulty)).ok(); }

int32_t GameSession::ai_difficulty_of(int32_t player) const {
    if (spec_.kind == SessionKind::Skirmish && player >= 0 && player < skirmish_slot_count(spec_.skirmish)) {
        const auto& v = spec_.skirmish.difficulties;
        if (static_cast<size_t>(player) < v.size() && v[static_cast<size_t>(player)] >= 0) return std::clamp(v[static_cast<size_t>(player)], 0, 2);
    }
    return std::clamp(spec_.difficulty, 0, 2);
}

void GameSession::apply_ai_difficulty(int32_t difficulty) {
    // SKIRMISH_SETUP 1.1 (0x28d760): GMM+0xb8 = d, then Set_Difficulty(d) on every PlayerList player that has an AI and is
    // not human, in player order. The spec follows (the descriptor written again), so a save and its rebuild carry d.
    const int32_t d = std::clamp(difficulty, 0, 2);
    spec_.difficulty = d;
    if (spec_.kind == SessionKind::Skirmish) spec_.skirmish.difficulties.assign(static_cast<size_t>(skirmish_slot_count(spec_.skirmish)), d);
    galactic::GalacticSim* gs = host_ ? host_->galactic_mode() ? host_->galactic_mode()->sim() : nullptr : nullptr;
    // gai1 t06: each player's row from the AIPlayerType start() took its row from (difficulty_row), else the fixed name.
    const auto row_of = [&](size_t p) {
        const std::array<std::string, 3>* type_rows = nullptr;
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
        if (data_->ai && p < difficulty_types_.size() && !difficulty_types_[p].empty())
            if (const ai::AiPlayerTypeDef* def = data_->ai->defs.find_player(difficulty_types_[p])) type_rows = &def->difficulty;
#endif
        return difficulty_row(data_->rules, type_rows, d);
    };
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (tactical_setup_) {
        tactical_setup_->difficulty = d;
        for (int32_t& v : tactical_setup_->player_difficulty) v = d;
    }
#endif
    if (gs)
        for (size_t p = 0; p < gs->players().size(); ++p) {
            const galactic::PlayerState& ps = gs->players()[p];
            if (ps.human) continue;
            const auto pi = static_cast<int32_t>(p);
            if (!ps.ai) {  // no AI system in the galaxy, but the battle's tactical AI may play it (default_tactical_ai_type)
                if (battles_) battles_->apply_ai_difficulty(pi, d);
                continue;
            }
            const uint32_t row = row_of(p);
            (void)gs->set_ai_difficulty(pi, row);
            // The setup row only where start() set one (the campaign setup, or an AIPlayerType's row, which may be
            // kNoIndex): a rebuild from the new spec sets the same.
            const bool typed = p < difficulty_types_.size() && !difficulty_types_[p].empty();
            if (p < setup_.players.size() && (typed || setup_.players[p].difficulty != galactic::kNoIndex)) setup_.players[p].difficulty = row;
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
            if (galactic_ai_) (void)galactic_ai_->set_difficulty(pi, d);
#endif
            if (battles_) battles_->apply_ai_difficulty(pi, d);
        }
    describe_session();
}

bool GameSession::set_fleet_cohesion(bool tight) {
    fleet_cohesion_ = tight;
    if (!host_ || replay_ || !battle()) return false;
    fleet_cohesion_sent_ = submit(fleet_cohesion_event(tight)).ok();
    return fleet_cohesion_sent_;
}
// L1/S4 wave 1: story UI notification through the command stream (port_event applies it).
bool GameSession::notify_story_ui(const sim::StoryUiNotification& n) {
    return host_ && host_->story() && submit(story_ui_event(n)).ok();
}

bool GameSession::story_esc() {
    sim::StorySession* story = host_ ? host_->story() : nullptr;
    return story && story->esc_goes_to_story() && submit(story_esc_event()).ok();
}

// --- P4 host: galactic special abilities (SpecialAbility 13) and their dialogs ---
bool GameSession::submit_special(commands::EventData ev) {
    if (!host_ || !submit(std::move(ev)).ok()) return false;
    dialog_open_ = false;
    return true;
}

bool GameSession::activate_special(uint32_t unit_id, uint32_t planet_id) {
    return host_ && submit(galactic::special_activate_event(planet_id, unit_id)).ok();
}

uint32_t slicer_ability(const galactic::GalacticSim& g, objects::ObjectHandle hero) {
    const objects::ObjectStore& st = g.store();
    if (!st.alive(hero)) return 0xFFFFFFFFu;
    const galactic::SpecialRules& sp = g.rules().special;
    for (const uint32_t a : sp.type(static_cast<uint32_t>(st.type(hero))).abilities)
        if (a < sp.abilities.size() && sp.abilities[a].cls == galactic::SpecialAbilityClass::Slicer) return a;
    return 0xFFFFFFFFu;
}

std::vector<galactic::SliceEntry> slice_rows(const galactic::GalacticSim& g, int32_t player, PlanetIndex planet, uint32_t hero_id) {
    const uint32_t ability = slicer_ability(g, g.store().find(static_cast<objects::ObjectId>(hero_id)));
    if (ability == 0xFFFFFFFFu) return {};
    return g.slice_entries(player, planet, ability);
}

bool GameSession::slice_tech(uint32_t type) {
    const galactic::GalacticSim* g = galaxy();
    if (!g || !dialog_open_ || dialog_.kind != galactic::kSpecialSlice) return false;
    const std::vector<galactic::SliceEntry> rows = slice_rows(*g, local_player_, dialog_.planet, dialog_.hero_id);
    for (const galactic::SliceEntry& e : rows)
        if (e.type == type)
            return submit_special(galactic::slice_event(dialog_.planet_id, dialog_.hero_id, type, e.price, e.chance, dialog_.respawn_seconds,
                                                        rows.size() == 1));
    return false;
}

bool black_market_row_enabled(const galactic::BlackMarketOffer& o, float credits) {
    return !o.purchased && static_cast<int32_t>(o.price + 0.5f) <= static_cast<int32_t>(credits + 0.5f);
}

bool GameSession::buy_black_market(uint32_t item) {
    const galactic::GalacticSim* g = galaxy();
    if (!g || !dialog_open_ || dialog_.kind != galactic::kSpecialBlackMarket || item >= g->rules().special.items.size()) return false;
    const objects::ObjectHandle hero = g->store().find(static_cast<objects::ObjectId>(dialog_.hero_id));
    for (const galactic::BlackMarketOffer& o : g->bm_offers(local_player_, dialog_.planet, hero)) {
        if (o.item != item) continue;
        if (!black_market_row_enabled(o, g->credits(local_player_))) return false;
        // 2.1 / 2.4: STORY_BUY_BLACK_MARKET at click time with the item Name, ahead of the purchase command and
        // whatever its outcome (story-UI command path, every plot set).
        sim::StoryUiNotification n;
        n.kind = sim::StoryUiEvent::BuyBlackMarket;
        n.player = local_player_;
        n.name = g->rules().special.items[item].name;
        notify_story_ui(n);  // no story session: nothing to tell
        return submit_special(galactic::black_market_purchase_event(dialog_.planet_id, dialog_.hero_id, g->rules().special.items[item].name_crc,
                                                                    o.price, dialog_.respawn_seconds));
    }
    return false;
}

bool GameSession::sabotage_structure(uint32_t structure_id) {
    const galactic::GalacticSim* g = galaxy();
    if (!g || !dialog_open_ || dialog_.kind != galactic::kSpecialSabotage) return false;
    const objects::ObjectHandle saboteur = g->store().find(static_cast<objects::ObjectId>(dialog_.hero_id));
    const objects::ObjectHandle structure = g->store().find(static_cast<objects::ObjectId>(structure_id));
    const int32_t cost = g->sabotage_cost(local_player_, dialog_.planet, structure, saboteur);
    if (cost < 1) return false;  // the dialog's rows: cost >= 1 (P4_SIM_SYSTEMS §2.4)
    return submit_special(galactic::sabotage_structure_event(dialog_.planet_id, dialog_.hero_id, structure_id, static_cast<float>(cost), 0.0f));
}

bool GameSession::hack_super_weapon() {
    const galactic::GalacticSim* g = galaxy();
    if (!g || !dialog_open_ || dialog_.kind != galactic::kSpecialHack) return false;
    return submit_special(galactic::hack_super_weapon_event(dialog_.planet_id, dialog_.hero_id, g->hack_cost()));
}

const std::vector<galactic::NeutralizeCandidate>& GameSession::neutralize_rows() const {
    static const std::vector<galactic::NeutralizeCandidate> kNone;
    return dialog_open_ && dialog_.kind == galactic::kSpecialNeutralize ? neutralize_rows_ : kNone;
}

bool neutralize_row_enabled(const galactic::NeutralizeCandidate& c, float credits) { return c.eligible && c.price() <= credits; }

bool GameSession::neutralize_hero(size_t row) {
    const galactic::GalacticSim* g = galaxy();
    const std::vector<galactic::NeutralizeCandidate>& rows = neutralize_rows();
    if (!g || row >= rows.size() || !neutralize_row_enabled(rows[row], g->credits(local_player_))) return false;
    return submit_special(galactic::neutralize_hero_event(dialog_.planet_id, dialog_.hero_id, rows[row]));
}

bool GameSession::corrupt_planet(int8_t type) {
    if (!dialog_open_ || dialog_.kind != galactic::kSpecialCorruption || type < 0 || type >= 8) return false;
    return submit_special(sim::corruption_command(dialog_.hero_id, dialog_.planet_id, type));
}

std::vector<galactic::GalacticEvent> GameSession::take_special_events() {
    std::vector<galactic::GalacticEvent> out;
    out.swap(special_events_);
    return out;
}

std::vector<galactic::GalacticEvent> GameSession::take_announce_events() {
    std::vector<galactic::GalacticEvent> out;
    out.swap(announce_events_);
    return out;
}

// One galactic event for the presentation tap (special events only; everything else is ignored).
bool GameSession::open_dialog(const galactic::GalacticSim& gs, const galactic::GalacticEvent& e, uint32_t kind) {
    if (e.planet >= gs.planets().size()) return false;
    dialog_ = SpecialDialog{};
    dialog_.kind = kind;
    dialog_.planet = e.planet;
    dialog_.planet_id = static_cast<uint32_t>(gs.store().id(gs.planets()[e.planet].object));
    dialog_.hero_id = static_cast<uint32_t>(e.object);
    dialog_.frame = host_->frame();
    dialog_open_ = true;
    return true;
}

void GameSession::tap_event(const galactic::GalacticSim& gs, const galactic::GalacticEvent& e) {
    using K = galactic::GalacticEventKind;
    if (e.kind == K::PlanetOwnerChanged || e.kind == K::CorruptionChanged || e.kind == K::FleetDeparted ||
        e.kind == K::ProductionBegin || e.kind == K::ProductionCanceled || e.kind == K::ProductionCompleted ||  // aud2 t03
        e.kind == K::LandInvade ||                                                                              // #999
        (e.kind == K::FleetArrived && e.value == galactic::kArrivePassThrough)) {  // marks the next departure a hop
        if (announce_events_.size() < 256) announce_events_.push_back(e);  // ui4 t08 (bounded when nobody takes them)
        return;
    }
    if (e.kind < K::SpecialDialog || e.kind >= K::Count) return;
    special_events_.push_back(e);
    const bool local = e.player == local_player_;
    switch (e.kind) {
        case K::SpecialDialog:
            ++special_stats_.dialogs;
            if (local && open_dialog(gs, e, static_cast<uint32_t>(e.other_player)))
                dialog_.respawn_seconds = commands::dequantize(galactic::kQuantDuration, static_cast<uint32_t>(e.value));
            break;
        case K::NeutralizeDialog:  // #71 t08: the panel, with the candidates the sim kept (neutralize_offer)
            ++special_stats_.dialogs;
            if (local && open_dialog(gs, e, galactic::kSpecialNeutralize)) neutralize_rows_ = gs.neutralize_offer();
            break;
        case K::SpecialError: ++special_stats_.errors; break;
        case K::SpecialApplied: ++special_stats_.applied; break;
        case K::BlackMarketPurchase: ++special_stats_.purchases; break;
        case K::GalacticSabotage: ++special_stats_.sabotages; break;
        case K::SabotageVigilance: ++special_stats_.vigilance; break;
        case K::PlanetDestroyed: ++special_stats_.planets_destroyed; break;
        case K::SuperWeaponHacked: ++special_stats_.hacks; break;
        case K::HeroRespawnScheduled: ++special_stats_.respawns_scheduled; break;
        case K::HeroRespawned: ++special_stats_.respawned; break;
        case K::TypeUnlocked: ++special_stats_.types_unlocked; break;
        case K::Slice:
            ++special_stats_.slices;
            if (e.value == 0) ++special_stats_.slice_successes;
            break;
        default: break;
    }
}

// The galactic event stream since the last tap (the sim appends in stream order; StorySession drains it at T9, a session
// without a story drains it here after the tick). Presentation only: reads events, never sim state changes. Events
// raised inside T9 are tapped from the story's later drain rounds (start(): StorySession::set_drain_tap).
void GameSession::tap_events(bool story_drains) {
    sim::GalacticMode* gm = host_ ? host_->galactic_mode() : nullptr;
    galactic::GalacticSim* gs = gm ? gm->sim() : nullptr;
    if (!gs) return;
    const std::vector<galactic::GalacticEvent>& ev = gs->events();
    if (events_seen_ > ev.size()) events_seen_ = 0;
    for (size_t i = events_seen_; i < ev.size(); ++i) tap_event(*gs, ev[i]);
    events_seen_ = ev.size();
    if (story_drains) events_seen_ = 0;  // T9 drains the stream right after this tap
    else if (!host_->story()) {          // no story session: the stream is drained here (bounded growth)
        std::vector<galactic::GalacticEvent> drop;
        gs->drain_events(drop);
        events_seen_ = 0;
    }
}

void GameSession::after_tick() {
    save_cache_.reset();  // N1 / t09: a checked save is stale once the session ticked
    save_checked_ = false;
    collect_presentation();
    tap_events(false);
    land_skirmish_invade();
    // [port] fleet cohesion: a battle whose setting differs from the preference (a new battle starts loose) gets it
    if (!replay_ && !fleet_cohesion_sent_ && local_player_ >= 0)
        if (const sim::TacticalBattle* b = battle(); b && b->fleet_cohesion(static_cast<uint8_t>(local_player_)) != fleet_cohesion_)
            fleet_cohesion_sent_ = submit(fleet_cohesion_event(fleet_cohesion_)).ok();
    if (banner_sent_ && (!battles_ || !battles_->linked_banner_up())) banner_sent_ = false;  // story t13
}

// the battle's presentation events of this tick (drained, so the battle's list never grows); arming the battle
// here covers a battle started inside this tick and one loaded from a save.
void GameSession::collect_presentation() {
    presentation_.clear();
    presentation_.swap(dropped_presentation_);  // #50 t09: a battle that ended inside this tick: its last events first
    if (!presentation_on_ || !battles_) {
        presentation_.clear();
        return;
    }
    if (sim::TacticalBattle* b = battles_->battle()) {
        b->set_emit_presentation(true);
        b->records().drain_presentation(presentation_);
    }
}

void GameSession::set_presentation_events(bool on) {
    presentation_on_ = on;
    presentation_.clear();
    dropped_presentation_.clear();
    if (battles_)
        if (sim::TacticalBattle* b = battles_->battle()) b->set_emit_presentation(on);
}

// --- OI host: Lua presentation -> frame pacing and the parity CRC (legacy docs/re/MAIN_LOOP.md §1.5, legacy docs/re/COMMANDS.md §7.1 step 6) ---
// Runs inside the tick right after T9, so the lock the story VMs left this tick decides this tick's parity capture (T13)
// and the next pacing decisions. The presentation state is computed by the story VMs on the sim tick, so a replay (or the
// presentation-off check) reads the same lock. [port] ParityFrameOptions is written whole (no other owner sets it yet:
// scoring / mode byte / land condition are not modelled) and only when the lock changes, so runs that never enter a
// cinematic keep the default options.
void GameSession::after_story(sim::SimHost& h) {
    sync_rate_lock(h);
    if (rate_lock_) ++rate_lock_ticks_;
}

void GameSession::sync_rate_lock(sim::SimHost& h) {
    bool lock = false;
    if (rate_lock_source_) {
        lock = rate_lock_source_();
    } else {
#ifdef ALAMO_SIM_HAVE_STORY
        if (sim::StorySession* st = h.story())
            if (const lua::PresentationLog* log = st->presentation()) {
                lock = log->state().cinematic_rate_lock();
                // binding-consumer: Cancel_Fast_Forward (0x6aa1e0 -> HUD 0x2f4a80: fast mode back to normal speed, the
                // fast-forward button reset; legacy docs/re/MCX6_T05_CINEMATIC_BINDINGS.md §5). [port] The port's b_fast_forward has
                // no pressed state to reset.
                if (!log->state().fast_forward && h.pacing().fast()) h.pacing().set_fast(false);  // Lua Cancel_Fast_Forward
            }
#endif
    }
    if (lock != rate_lock_) {
        rate_lock_ = lock;
        h.pacing().set_cinematic_lock(lock || pres_lock_);
        ParityFrameOptions po;
        po.invert = !lock;
        h.crc_registry().set_parity_options(po);
    }
}

void GameSession::set_presentation_rate_lock(bool on) {
    pres_lock_ = on;
    if (host_) host_->pacing().set_cinematic_lock(rate_lock_ || pres_lock_);
}

void GameSession::set_fast_forward(bool on) {
    if (!host_) return;
    save_checked_ = false;  // N1 / t09: the story's presentation state changes
    host_->pacing().set_fast(on);
#ifdef ALAMO_SIM_HAVE_STORY
    if (sim::StorySession* st = host_->story())
        if (lua::PresentationLog* log = st->presentation()) log->set_fast_forward(on);
#endif
}
// --- end OI host ---

// SimHost port hook: PortExtension events of the game host, and original events no sim system handled. Every answer is
// decided from sim state at the command phase, so a replay gets the same results.
commands::RejectReason GameSession::port_event(uint8_t player, const commands::EventData& ev) {
    using R = commands::RejectReason;
    const bool local = static_cast<int32_t>(player) == local_player_;  // [port] SP: the local player only
    if (ev.type() == commands::EventType::Withdrawl) {
        // legacy docs/re/COMMANDS.md id 49 (no payload; the player = the header's) -> AutoResolve Set_Retreating(player)
        // (P4_SIM_SYSTEMS §9.2): ConflictManager::set_retreating. The executor ignores its result, so an early, late or
        // second Withdraw is a silent drop: the command itself succeeds.
        ++port_stats_.withdraw;
        if (battles_ && battles_->conflicts().set_retreating(static_cast<int32_t>(player))) ++port_stats_.withdraw_accepted;
        else ++port_stats_.withdraw_dropped;
        return R::None;
    }
    if (ev.type() != commands::EventType::PortExtension) return R::Unhandled;
    const uint32_t sub = ev.u("subtype");
    if (sub == commands::kFleetGroupSubtype) {  // [port] fleet groups: TacticalBattle::fleet_group_command (NotAllowed while off)
        sim::TacticalBattle* battle = battles_ ? battles_->battle() : nullptr;
        sim::TacticalMode* tm = host_ ? host_->tactical() : nullptr;
        if (!battle || !tm) return R::NotAllowed;
        return battle->fleet_group_command(*tm, player, ev.bytes_view("data"), host_->selection(player));
    }
    if (sub == kBattleChoiceSubtype) {  // the pending-battle choice (local player, Vote state only)
        const std::span<const uint8_t> b = ev.bytes_view("data");
        if (!local || b.size() != 1) return R::NotAllowed;
        if (battles_->conflicts().state() != galactic::ConflictState::Vote) return R::NotAllowed;
        const auto c = static_cast<galactic::BattleChoice>(b[0]);
        if (c != galactic::BattleChoice::Fight && c != galactic::BattleChoice::AutoResolve && c != galactic::BattleChoice::Retreat)
            return R::NotAllowed;
        battles_->conflicts().choose(c);
        choice_sent_ = false;
        return R::None;
    }
    if (sub == kTacticalAutoResolveSubtype) {
        // P4_SIM_SYSTEMS §9.3 / BT §4.5: the tactical IDC_AUTORESOLVE for the issuer -> CampaignBattles::auto_resolve_battle
        // (gate = the retreat coordinator's can-retreat check; the battle ends at the next battle update, resolved by the
        // galaxy from tactical). Refused when the gate refuses or no battle runs.
        ++port_stats_.tactical_auto_resolve;
        const std::span<const uint8_t> b = ev.bytes_view("data");
        if (!local || b.size() != 1 || !battles_ || !battles_->auto_resolve_battle(static_cast<int32_t>(player))) {
            ++port_stats_.tactical_auto_resolve_refused;
            return R::NotAllowed;
        }
        return R::None;
    }
    if (sub == kAiDifficultySubtype) {  // the Gameplay options difficulty, any issuer (one game-wide setting)
        const std::span<const uint8_t> b = ev.bytes_view("data");
        if (b.size() != 1 || b[0] > 2) return R::NotAllowed;
        apply_ai_difficulty(b[0]);
        ++port_stats_.ai_difficulty;
        return R::None;
    }
    if (sub == commands::kPortFleetCohesionSubtype) {
        // [port: Gabriel 2026-11-13] fleet cohesion: the issuer's setting in the running battle (refused without one)
        const std::span<const uint8_t> b = ev.bytes_view("data");
        if (local) fleet_cohesion_sent_ = false;
        sim::TacticalBattle* tb = battles_ ? battles_->battle() : nullptr;
        if (b.size() != 1 || b[0] > 1 || !tb || tb->finished()) return R::NotAllowed;
        tb->set_fleet_cohesion(player, b[0] != 0);
        return R::None;
    }
    if (sub == kStoryEscSubtype) {
        // bkc1 t01 (story_ui.hpp): Story_Handle_Esc for every active plot of the current mode. The cinematic camera was
        // on when the key was sent; the call is not gated again here (retail calls it at once, before any tick).
        sim::StorySession* story = host_ ? host_->story() : nullptr;
        if (!local) return R::NotAllowed;
        if (story) story->handle_esc();
        ++port_stats_.story_esc;
        return R::None;
    }
    if (sub == kStoryUiSubtype) {
        // L1/S4 wave 1 (story_ui.hpp): the local player's UI notification -> StorySession::notify_ui (queued there, routed
        // at the next T9; `tactical` ones to the attached tactical plot set). Dropped (the command still succeeds) without
        // a story session.
        sim::StoryUiNotification n;
        if (!local || !read_story_ui_event(ev, n)) {
            ++port_stats_.story_ui_dropped;
            return R::NotAllowed;
        }
        n.player = static_cast<int32_t>(player);
        sim::StorySession* story = host_ ? host_->story() : nullptr;
        if (!story) {
            ++port_stats_.story_ui_dropped;
            return R::None;
        }
        story->notify_ui(n);
        ++port_stats_.story_ui;
        return R::None;
    }
#ifdef ALAMO_GAME_HAVE_UI
    bool p = false;
    if (!ui::read_pause_event(ev, p)) return R::Unhandled;
    if (!local) return R::NotAllowed;
    if (p && !replay_) paused_ = true;
    ++pause_events_;
    return R::None;
#else
    return R::Unhandled;
#endif
}
// --- end P4 host ---

commands::SubmitResult GameSession::submit(commands::EventData ev) {
    ++submits_;
    return host_->submit(static_cast<uint8_t>(local_player_), std::move(ev));
}


// --- N1 / t09: save / load (game_session.hpp file comment) ---
namespace {

// 5 = #1014: the host's story fade and letterbox bars as a section after the build tab (set_overlay_writer);
// 4 = #1003: the galactic build tab (HUD +0x21ac, GALACTIC_DIALOGS §5.1.1) after banner_sent_; 3 = #921: the linked
// banner's Begin in flight (banner_sent_) after the presentation section; 2 = ref4 t01: the host's
// presentation state follows as a section (game_session.hpp, set_presentation_writer); 1 = none. Only the current version
// is read (docs/DECISIONS.md "Save versions: only the current one until 1.0").
constexpr uint32_t kGameChunkVersion = 5;

std::string join_names(const std::vector<std::string>& v) {
    std::string s;
    for (const std::string& n : v) {
        if (!s.empty()) s += ',';
        s += n;
    }
    return s;
}

std::vector<std::string> split_names(std::string_view s) {
    std::vector<std::string> out;
    while (!s.empty()) {
        const size_t c = s.find(',');
        out.emplace_back(s.substr(0, c));
        if (c == std::string_view::npos) break;
        s.remove_prefix(c + 1);
    }
    return out;
}

const char* flag(bool b) { return b ? "1" : "0"; }

// an int list as "a,b,c" (descriptor options) and back (an entry that is not a number reads as -1).
std::string join_ints(const std::vector<int32_t>& v) {
    std::string s;
    for (const int32_t n : v) {
        if (!s.empty()) s += ',';
        s += std::to_string(n);
    }
    return s;
}

std::vector<int32_t> split_ints(std::string_view s) {
    std::vector<int32_t> out;
    for (const std::string& t : split_names(s)) {
        int32_t n = -1;
        const auto [p, ec] = std::from_chars(t.data(), t.data() + t.size(), n);
        out.push_back(ec == std::errc() && p == t.data() + t.size() ? n : -1);
    }
    return out;
}

sim::SessionPlayer session_player(const galactic::GalacticRules& rules, const galactic::PlayerSetup& ps, std::string ai_type) {
    sim::SessionPlayer p;
    p.faction = ps.faction < rules.factions.size() ? rules.factions[ps.faction].name : std::string();
    p.human = ps.human;
    p.ai = ps.ai;
    p.ai_type = std::move(ai_type);
    p.difficulty = ps.difficulty < rules.difficulties.size() ? rules.difficulties[ps.difficulty].name : std::string();
    return p;
}

// SessionDescriptor option -> SessionSpec field (spec_from_save). Every key must be present: a save without one was
// not written by this build's describe_session.
struct OptionReader {
    const sim::SessionDescriptor& d;
    std::string missing;
    std::string_view text(const char* key) {
        for (const auto& [k, v] : d.options)
            if (k == key) return v;
        if (missing.empty()) missing = key;
        return {};
    }
    bool boolean(const char* key) { return text(key) == "1"; }
    bool has(const char* key) const {
        for (const auto& [k, v] : d.options)
            if (k == key) return true;
        return false;
    }
    int64_t integer(const char* key) {
        const std::string_view v = text(key);
        int64_t n = 0;
        const auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
        if ((ec != std::errc() || p != v.data() + v.size()) && missing.empty()) missing = std::string(key) + " (not a number)";
        return n;
    }
    uint32_t u32(const char* key) { return static_cast<uint32_t>(std::clamp<int64_t>(integer(key), 0, 0xFFFFFFFFll)); }
    int32_t i32(const char* key) { return static_cast<int32_t>(std::clamp<int64_t>(integer(key), -0x80000000ll, 0x7FFFFFFFll)); }
};

}  // namespace

void GameSession::describe_session() {
    const GameData& dd = *data_;
    sim::SessionDescriptor d;
    const bool campaign = spec_.kind == SessionKind::Campaign;
    d.kind = campaign ? kCampaignKind : kSkirmishKind;
    d.campaign = campaign ? spec_.campaign : spec_.skirmish_map;
    d.data_root = dd.root;
    d.data_args = dd.args;
    for (size_t p = 0; p < setup_.players.size(); ++p)
        d.setup.push_back(session_player(dd.rules, setup_.players[p], p < ai_types_.size() ? ai_types_[p] : std::string()));
    d.difficulty = difficulty_name(spec_.difficulty);  // the session's (menu) difficulty; each player's row is in d.setup
    // Every SessionSpec field that changes what a tick computes (the seed is SimConfig's).
    d.set_option("spec.faction", spec_.faction);
    d.set_option("spec.difficulty", std::to_string(spec_.difficulty));
    d.set_option("spec.aggressor_period", std::to_string(spec_.aggressor_period));
    d.set_option("spec.battle_max_frames", std::to_string(spec_.battle_max_frames));
    d.set_option("spec.battle_end_hold_frames", std::to_string(spec_.battle_end_hold_frames));
    d.set_option("spec.battle_order_interval", std::to_string(spec_.battle_order_interval));
    d.set_option("spec.tactical_ai", flag(spec_.tactical_ai));
    d.set_option("spec.animation", flag(spec_.animation));
    d.set_option("spec.galactic_ai", flag(spec_.galactic_ai));
    d.set_option("spec.story", flag(spec_.story));
    d.set_option("spec.ask_battle_choice", flag(spec_.ask_battle_choice));
    if (spec_.fleet_groups) d.set_option("spec.fleet_groups", flag(true));  // [port] fleet groups: written only when on
    // Game.InterventionsEnabled's off state (written only when off; a story LOAD_CAMPAIGN reward carries it on).
    if (!spec_.interventions_enabled()) d.set_option("spec.interventions_off", flag(true));
    // #914: a campaign's advanced options (written only when on; absent = the campaign's own). start() writes their
    // credits and tech into setup_, which the data fingerprint below hashes, so a load must build the same setup_.
    if (campaign && spec_.game_options) {
        d.set_option("spec.game_options", flag(true));
        d.set_option("spec.start_credits", std::to_string(spec_.start_credits));
        d.set_option("spec.start_tech", std::to_string(spec_.start_tech));
        d.set_option("spec.max_tech", std::to_string(spec_.max_tech));
        d.set_option("spec.auto_resolve_option", std::to_string(spec_.auto_resolve_option));
        d.set_option("spec.random_events", flag(spec_.random_events));
    }
    if (!campaign) {
        const SkirmishSetup& s = spec_.skirmish;
        d.set_option("skirmish.human_faction", s.human_faction);
        d.set_option("skirmish.ai_faction", s.ai_faction);
        d.set_option("skirmish.units_human", join_names(s.units_human));
        d.set_option("skirmish.units_ai", join_names(s.units_ai));
        d.set_option("skirmish.ground_human", join_names(s.ground_human));
        d.set_option("skirmish.ground_ai", join_names(s.ground_ai));
        d.set_option("skirmish.planet_type", s.planet_type);
        d.set_option("skirmish.land", flag(s.land));
        if (s.control_points) d.set_option("skirmish.control_points", "1");  // ccpgt t02 (absent in older saves: off)
        // the slots after the first two, the teams and the slot difficulties (absent: two slots, own teams, the
        // session difficulty).
        if (!s.extra_slots.empty()) {
            d.set_option("skirmish.extra_slots", std::to_string(s.extra_slots.size()));
            for (size_t k = 0; k < s.extra_slots.size(); ++k) {
                const std::string key = "skirmish.slot" + std::to_string(k + 2) + ".";
                d.set_option(key + "faction", s.extra_slots[k].faction);
                d.set_option(key + "units", join_names(s.extra_slots[k].units));
                d.set_option(key + "ground", join_names(s.extra_slots[k].ground));
            }
        }
        if (!s.teams.empty()) d.set_option("skirmish.teams", join_ints(s.teams));
        if (!s.difficulties.empty()) d.set_option("skirmish.difficulties", join_ints(s.difficulties));
        if (skirmish_map_battle()) {  // skm1 t01 / t02 (absent: an older save, the galactic-hop skirmish)
            const sim::BattleConfig::SkirmishOptions& o = spec_.skirmish_options;
            d.set_option("skirmish.map_battle", "1");
            d.set_option("skirmish.credits", std::to_string(o.credits));
            d.set_option("skirmish.win_condition", std::to_string(o.win_condition));
            d.set_option("skirmish.option_flags", std::to_string((o.heroes ? 1 : 0) | (o.starting_units ? 2 : 0) | (o.super_weapons ? 4 : 0) |
                                                                  (o.prebuilt_base ? 8 : 0)));
        }
    }
    // What this build attached (a save from a build without the AI / story / animation is not this session).
    d.set_option("run.galactic_ai", flag(galactic_ai_running()));
    d.set_option("run.story", flag(story_running()));
#ifdef ALAMO_SIM_HAVE_ANIM
    d.set_option("run.animation", flag(anim_ != nullptr));
#else
    d.set_option("run.animation", "0");
#endif
    // Data fingerprint: object types, galactic rules + this galaxy, and the AI inputs (alamo_headless save_run).
    StateHasher h;
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    if (galactic_ai_ && dd.ai) {
        h.u32(static_cast<uint32_t>(dd.ai->plan_files.size()));
        for (const std::string& f : dd.ai->plan_files) h.str(f);
        h.u32(static_cast<uint32_t>(dd.ai->defs.goals.size()));
        h.u32(static_cast<uint32_t>(dd.ai->equations.size()));
    }
#endif
    h.u32(static_cast<uint32_t>(ai_types_.size()));
    for (const std::string& t : ai_types_) h.str(t);
    d.data_fingerprint = sim::combine_fingerprints({dd.types_fingerprint(), sim::fingerprint_galactic(dd.rules, setup_), h.digest()});
    d.writer = "alamo_game (N1 t09)";
    d.type_names.reserve(dd.types.size());  // #144: Load anyway names a removed type
    for (size_t t = 0; t < dd.types.size(); ++t) d.type_names.emplace_back(dd.types.name(static_cast<objects::TypeIndex>(t)));
    d.mods = save_mods(dd.mods);  // the stack, for a readable refusal (empty without mods: v1 bytes)
    host_->set_session(std::move(d));
}

void GameSession::write_game_state(ByteWriter& w) const {
    w.u32(kGameChunkVersion);
    w.boolean(paused_).boolean(pause_pending_).boolean(invaded_).boolean(choice_sent_);
    w.u64(static_cast<uint64_t>(events_seen_));
    put_section(w, [this](ByteWriter& s) {
        if (presentation_writer_) presentation_writer_(s);
        else s.raw(loaded_presentation_);
    });
    w.boolean(banner_sent_);
    w.boolean(build_tab_source_ ? build_tab_source_() : loaded_build_tab_space_);  // v4 (#1003)
    put_section(w, [this](ByteWriter& s) {  // v5 (#1014)
        if (overlay_writer_) overlay_writer_(s);
        else s.raw(loaded_overlay_);
    });
}

bool GameSession::read_game_state(ByteReader& r) {
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("game (GameSession)", version, {kGameChunkVersion})) return false;
    const bool paused = r.boolean(), pending = r.boolean(), invaded = r.boolean(), choice = r.boolean();
    const uint64_t seen = r.u64();
    std::vector<uint8_t> presentation;
    if (!get_section(r, [&](ByteReader& s) {
            const std::span<const uint8_t> b = s.raw(s.remaining());
            presentation.assign(b.begin(), b.end());
            return true;
        }))
        return false;
    const bool banner = r.boolean();
    const bool space_tab = r.boolean();  // v4 (#1003)
    std::vector<uint8_t> overlay;        // v5 (#1014)
    if (!get_section(r, [&](ByteReader& s) {
            const std::span<const uint8_t> b = s.raw(s.remaining());
            overlay.assign(b.begin(), b.end());
            return true;
        }))
        return false;
    if (!r.ok()) return false;
    banner_sent_ = banner;
    loaded_build_tab_space_ = space_tab;
    loaded_overlay_ = std::move(overlay);
    overlay_taken_ = false;
    loaded_presentation_ = std::move(presentation);
    presentation_taken_ = false;
    paused_ = paused;
    pause_pending_ = pending;
    invaded_ = invaded;
    choice_sent_ = choice;
    events_seen_ = static_cast<size_t>(std::min<uint64_t>(seen, 0xFFFFFFFFull));  // tap_events clamps to the stream
    return true;
}

std::optional<std::vector<uint8_t>> GameSession::take_loaded_presentation() {
    if (presentation_taken_ || loaded_presentation_.empty()) return std::nullopt;
    presentation_taken_ = true;
    return loaded_presentation_;
}

std::optional<std::vector<uint8_t>> GameSession::take_loaded_overlay() {
    if (overlay_taken_ || loaded_overlay_.empty()) return std::nullopt;
    overlay_taken_ = true;
    return loaded_overlay_;
}

std::string GameSession::save_blocker() const {
    if (!started_ || !host_) return "no game is running";
    if (spec_.attract) return "the attract demo cannot be saved";
    if (replay_) return "a replay cannot be saved";
    std::string why;
    if (!host_->save_allowed(&why)) return why.empty() ? std::string("the game cannot be saved now") : why;
    return {};
}

std::string GameSession::check_save() {
    std::string why = save_blocker();
    if (!why.empty()) {
        save_cache_.reset();
        save_checked_ = false;
        return why;
    }
    const uint64_t frame = host_->frame();
    if (save_checked_ && save_check_frame_ == frame && save_check_submits_ == submits_) return save_refusal_;
    save_cache_.reset();
    // No CRC record here: asking (the dialog, the menu, the autosave check) is not a save (save_written records it).
    SaveFile f;
    std::string err;
    if (!host_->save(f, &err)) {
        why = err.empty() ? std::string("the save failed") : err;
    } else {
        // save_file.hpp contract: every real chunk starts with its u32 version, so an empty chunk is a participant that
        // wrote nothing (a host-added SaveParticipant with an empty writer): its read fails, the save could not be loaded.
        for (const SaveChunk& c : f.chunks())
            if (c.data.empty()) {
                why = c.name + ": pending (this system cannot be saved yet)";
                break;
            }
    }
    if (why.empty()) save_cache_ = std::move(f);
    save_refusal_ = why;
    save_checked_ = true;
    save_check_frame_ = frame;
    save_check_submits_ = submits_;
    return why;
}

bool GameSession::save(SaveFile& out, const SaveMeta& meta, std::string* err) {
    const std::string why = check_save();
    if (!why.empty() || !save_cache_) {
        if (err) *err = why.empty() ? std::string("the save failed") : why;
        return false;
    }
    out = std::move(*save_cache_);
    save_cache_.reset();
    save_checked_ = false;  // handed out: a second save at this frame saves again
    // #149: the cached file holds this session's chunk as of the check (the save dialog checks when it opens). The session
    // does not tick behind the dialog, but the host's presentation state (the App's StoryPresenter) runs on wall time, so
    // the chunk is written again at the click: a line or flash that ended behind the dialog does not come back after a load.
    if (const SaveChunk* g = out.find("game")) {
        ByteWriter w;
        write_game_state(w);
        out.replace("game", g->version, w);
    }
    out.description = encode_description(meta);
    return true;
}

void GameSession::save_written() {
    // DECISIONS.md "A save records its CRC when it is written": the CRC record is taken once the save file has replaced its
    // destination, at the save tick (checkpoint cadence; no-op when this tick already has a record, so saves sharing a tick
    // add one). Opening or cancelling the dialog, a refused save and a failed write add none.
    if (host_) host_->capture_crc_now();
}

SaveMeta GameSession::save_meta(std::string name, int64_t saved_at) const {
    SaveMeta m;
    m.name = std::move(name);
    const bool campaign = spec_.kind == SessionKind::Campaign;
    m.kind = campaign ? "campaign" : "skirmish";
    m.campaign = campaign ? spec_.campaign : spec_.skirmish_map;
    m.difficulty = std::clamp(spec_.difficulty, 0, 2);
    m.saved_at = saved_at;
    m.playthrough = playthrough_;
    m.playthrough_started = playthrough_started_;
    if (host_) m.tick = host_->frame();
    if (const galactic::GalacticSim* g = galaxy()) {
        const int32_t lp = local_player_;
        if (lp >= 0 && static_cast<size_t>(lp) < g->players().size()) {
            const uint32_t f = g->players()[static_cast<size_t>(lp)].faction;
            if (f < g->rules().factions.size()) {
                m.faction = g->rules().factions[f].name;
                m.faction_icon = g->rules().factions[f].icon;
            }
        }
        const int32_t frame = std::max(g->frame(), 0);
        m.game_seconds = static_cast<uint64_t>(frame) / 30u;
        const int32_t period = galactic::econ::fiscal_period_frames(g->rules().constants.fiscal_cycle_seconds);
        if (campaign && period > 0) m.week = static_cast<uint32_t>(frame / period) + 1u;
        // A skirmish is its battle: its clock is the battle's (0:00 while the fleet is still on its way), not the galaxy's.
        if (!campaign) {
            const auto b = sim::live_battle_view(battle());
            m.game_seconds = b ? b->frame() / 30u : 0u;
        }
    }
    return m;
}

bool GameSession::spec_from_save(const SaveFile& save, SessionSpec& out, std::string* err) {
    auto fail = [err](std::string m) {
        if (err) *err = std::move(m);
        return false;
    };
    sim::SessionDescriptor d;
    std::string e;
    if (!sim::read_session(save, d, &e)) return fail(e.empty() ? std::string("no session descriptor") : e);
    // the save's choice and run options go through the one builder (make_session_spec, GameKind::Saved).
    SessionChoice c;
    c.kind = GameKind::Saved;
    if (d.kind == kCampaignKind) {
        c.saved_kind = SessionKind::Campaign;
        c.campaign = d.campaign;
    } else if (d.kind == kSkirmishKind) {
        c.saved_kind = SessionKind::Skirmish;
        c.map = d.campaign;
    } else {
        return fail("not an alamo_game save (session kind '" + d.kind + "')");
    }
    OptionReader o{d, {}};
    SessionOptions so;
    so.seed = d.seed;
    c.faction = std::string(o.text("spec.faction"));
    c.difficulty = static_cast<int32_t>(std::clamp<int64_t>(o.integer("spec.difficulty"), 0, 2));
    so.aggressor_period = o.u32("spec.aggressor_period");
    so.battle_max_frames = o.u32("spec.battle_max_frames");
    so.battle_end_hold_frames = o.u32("spec.battle_end_hold_frames");
    so.battle_order_interval = o.u32("spec.battle_order_interval");
    so.tactical_ai = o.boolean("spec.tactical_ai");
    so.animation = o.boolean("spec.animation");
    so.galactic_ai = o.boolean("spec.galactic_ai");
    so.story = o.boolean("spec.story");
    so.ask_battle_choice = o.boolean("spec.ask_battle_choice");
    so.fleet_groups = o.has("spec.fleet_groups") && o.boolean("spec.fleet_groups");  // [port] absent = off
    c.interventions_off = o.has("spec.interventions_off") && o.boolean("spec.interventions_off");  // mcx8 t07, absent = on
    if (c.saved_kind == SessionKind::Campaign && o.has("spec.game_options") && o.boolean("spec.game_options")) {  // #914, absent = off
        CampaignOptions& g = c.game_options;
        g.set = true;
        g.credits = o.i32("spec.start_credits");
        g.start_tech = o.i32("spec.start_tech");
        g.max_tech = o.i32("spec.max_tech");
        g.auto_resolve = o.i32("spec.auto_resolve_option");
        g.random_events = o.boolean("spec.random_events");
    }
    if (c.saved_kind == SessionKind::Skirmish) {
        SkirmishSetup& sk = c.skirmish;
        sk.human_faction = std::string(o.text("skirmish.human_faction"));
        sk.ai_faction = std::string(o.text("skirmish.ai_faction"));
        sk.units_human = split_names(o.text("skirmish.units_human"));
        sk.units_ai = split_names(o.text("skirmish.units_ai"));
        sk.ground_human = split_names(o.text("skirmish.ground_human"));
        sk.ground_ai = split_names(o.text("skirmish.ground_ai"));
        sk.planet_type = std::string(o.text("skirmish.planet_type"));
        sk.land = o.boolean("skirmish.land");
        sk.control_points = o.has("skirmish.control_points") && o.boolean("skirmish.control_points");
        if (o.has("skirmish.extra_slots")) {  // skm2 t02
            const uint32_t n = std::min<uint32_t>(o.u32("skirmish.extra_slots"), 6);
            for (uint32_t k = 0; k < n; ++k) {
                const std::string key = "skirmish.slot" + std::to_string(k + 2) + ".";
                SkirmishSetup::ExtraSlot x;
                x.faction = std::string(o.text((key + "faction").c_str()));
                x.units = split_names(o.text((key + "units").c_str()));
                x.ground = split_names(o.text((key + "ground").c_str()));
                sk.extra_slots.push_back(std::move(x));
            }
        }
        if (o.has("skirmish.teams")) sk.teams = split_ints(o.text("skirmish.teams"));
        if (o.has("skirmish.difficulties")) sk.difficulties = split_ints(o.text("skirmish.difficulties"));
        c.skirmish_hop = !o.has("skirmish.map_battle");  // an older save is the galactic-hop skirmish
        if (!c.skirmish_hop) {
            sim::BattleConfig::SkirmishOptions& opt = c.skirmish_options;
            opt.set = true;
            opt.credits = static_cast<int32_t>(o.integer("skirmish.credits"));
            opt.win_condition = static_cast<uint8_t>(std::clamp<int64_t>(o.integer("skirmish.win_condition"), 0, 0xff));
            const int64_t f = o.integer("skirmish.option_flags");
            opt.heroes = (f & 1) != 0;
            opt.starting_units = (f & 2) != 0;
            opt.super_weapons = (f & 4) != 0;
            opt.prebuilt_base = (f & 8) != 0;
        }
    }
    if (!o.missing.empty()) return fail("save option " + o.missing + " missing");
    out = make_session_spec(c, so);
    return true;
}

bool GameSession::start_from_save(const SaveFile& save, std::string* err, const commands::CommandRecording* replay,
                                  commands::CommandRecording* record) {
    auto fail = [err](std::string m) {
        if (err) *err = std::move(m);
        return false;
    };
    if (started_) return fail("session already started");
    std::vector<std::string> diag;
    loading_ = true;
    const bool built = start(&diag, nullptr, nullptr);
    loading_ = false;
    if (!built) return fail("rebuild: " + (diag.empty() ? std::string("the session did not start") : diag.back()));
    std::string e;
    load_report_ = {};
    host_->set_allow_different_data(allow_different_data_);  // mcx3 t05
    if (!host_->load(save, &e, &load_report_)) {
        if (e.empty()) e = load_report_.text();
        if (load_report_.descriptor_error.empty())
            for (const std::string& c : load_report_.failed)
                if (const SaveChunk* ch = save.find(c); ch && ch->data.empty()) {
                    e = c + ": pending (the save holds no state for this system) - " + e;
                    break;
                }
        return fail(e);
    }
    sync_rate_lock(*host_);  // the loaded story's cinematic lock -> pacing + parity, as after T9
    // #912: the cohesion preference is not in the "game" chunk; a loaded battle holds the local player's setting, so
    // after_tick does not send the default back to it.
    if (local_player_ >= 0)
        if (const auto b = sim::live_battle_view(battle())) fleet_cohesion_ = b->fleet_cohesion(static_cast<uint8_t>(local_player_));
    load_point_ = {save.tick, commands::save_digest(save.encode())};
    if (replay) {
        if (!host_->replay_after_load(replay, load_point_, &e)) return fail("replay: " + e);
        replay_ = true;
        paused_ = pause_pending_ = false;  // a replay never pauses (port_event)
    } else if (record) {
        host_->record_after_load(record, load_point_);
    }
    loaded_ = true;
    return true;
}

void GameSession::record_to(commands::CommandRecording* rec) {
    if (!host_) return;
    if (loaded_) host_->record_after_load(rec, load_point_);
    else host_->record_to(rec);
}


bool save_game(GameSession& session, const std::string& dir, std::string_view name, const std::string& title, int64_t saved_at,
               std::string* path_out, std::string* err) {
    const std::string path = save_path(dir, name);
    if (path.empty()) {
        if (err) *err = "no save name";
        return false;
    }
    SaveMeta meta = session.save_meta(sanitize_save_name(name), saved_at);
    meta.title = title;
    SaveFile f;
    if (!session.save(f, meta, err) || !write_save_file(f, path, err)) return false;
    session.save_written();
    if (path_out) *path_out = path;
    return true;
}

std::vector<sim::SaveMod> save_mods(const std::vector<vfs::ModDescriptor>& mods) {
    std::vector<sim::SaveMod> out;
    for (const vfs::ModDescriptor& m : mods) out.push_back(sim::SaveMod{m.key(), m.name, m.version, m.content_hash});
    return out;
}

std::unique_ptr<GameSession> load_game(const GameData& data, jobs::JobSystem& js, const std::string& path, std::string* err,
                                       const commands::CommandRecording* replay, commands::CommandRecording* record, SaveFile* file_out,
                                       bool allow_different_data, bool* different_data) {
    if (different_data) *different_data = false;
    SaveFile f;
    std::string e;
    if (!read_save_file(path, f, &e)) {  // a UTF-8 path (save_games.hpp PATHS)
        if (err) *err = e.empty() ? std::string("not a readable save") : e;
        return nullptr;
    }
    SessionSpec spec;
    if (!GameSession::spec_from_save(f, spec, &e)) {
        if (err) *err = e;
        return nullptr;
    }
    auto s = std::make_unique<GameSession>(data, js, std::move(spec));
    s->set_allow_different_data(allow_different_data);
    if (!s->start_from_save(f, &e, replay, record)) {
        if (different_data) *different_data = s->load_report().different_data && !s->load_report().loaded_with_different_data;
        if (err) *err = s->load_report().different_data && !s->load_report().loaded_with_different_data ? s->load_report().descriptor_error : e;
        return nullptr;  // the half-loaded session is discarded here
    }
    if (SaveMeta m; decode_description(f.description, m)) s->set_playthrough(std::move(m.playthrough), m.playthrough_started);
    if (file_out) *file_out = std::move(f);
    return s;
}

}  // namespace alamo::game
