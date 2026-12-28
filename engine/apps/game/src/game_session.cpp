#include <mutex>
#include <unordered_map>
#include <cassert>
#include "alamo/game/game_session.hpp"
#include "alamo/core/diagnostics.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/log_file.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <iterator>
#include <span>
#include <string_view>

#include "alamo/commands/fleet_group.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/game/battle_orders.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/sim/battle_ai.hpp"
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

namespace {
thread_local uint32_t t_presentation_guard_depth = 0;

struct OwnerGuardEntry {
    bool bound = false;
    std::thread::id owner_tid{};
    bool assert_on_violation = false;
    uint64_t violations = 0;
};

std::mutex& owner_guard_mutex() {
    static std::mutex m;
    return m;
}
std::unordered_map<const GameSession*, OwnerGuardEntry>& owner_guard_table() {
    static std::unordered_map<const GameSession*, OwnerGuardEntry> t;
    return t;
}
std::atomic<uint32_t>& owner_guard_active_count() {
    static std::atomic<uint32_t> n{0};
    return n;
}
}  // namespace


int32_t custom_tech_offset(const galactic::GalacticRules& rules, uint32_t faction) {
    return faction < rules.factions.size() && rules.factions[faction].displayed_tech_level_adjustment != 0 ? -1 : 0;
}

GameSession::GameSession(const GameData& data, jobs::JobSystem& js, SessionSpec spec, StoryTextLookup story_text)
    : data_(&data), js_(&js), spec_(std::move(spec)), story_text_lookup_(std::move(story_text)) {}

GameSession::~GameSession() {
    diagnostics::end_session(this);
    { std::lock_guard<std::mutex> lock(owner_guard_mutex()); auto& tbl = owner_guard_table(); if (const auto it = tbl.find(this); it != tbl.end()) { if (it->second.bound) owner_guard_active_count().fetch_sub(1, std::memory_order_release); tbl.erase(it); } }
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


GameSession::ScopedPresentationGuard::ScopedPresentationGuard() { ++t_presentation_guard_depth; }
GameSession::ScopedPresentationGuard::~ScopedPresentationGuard() {
    if (t_presentation_guard_depth > 0) --t_presentation_guard_depth;
}

bool GameSession::presentation_read_guarded() { return t_presentation_guard_depth > 0; }

void GameSession::bind_owner_thread(std::thread::id tid) {
    std::lock_guard<std::mutex> lock(owner_guard_mutex());
    OwnerGuardEntry& e = owner_guard_table()[this];
    if (!e.bound) owner_guard_active_count().fetch_add(1, std::memory_order_release);
    e.bound = true;
    e.owner_tid = tid;
}

void GameSession::clear_owner_thread() {
    std::lock_guard<std::mutex> lock(owner_guard_mutex());
    auto& tbl = owner_guard_table();
    if (const auto it = tbl.find(this); it != tbl.end()) {
        if (it->second.bound) owner_guard_active_count().fetch_sub(1, std::memory_order_release);
        it->second.bound = false;
        it->second.owner_tid = {};
    }
}

void GameSession::set_assert_on_live_read_violation(bool on) {
    std::lock_guard<std::mutex> lock(owner_guard_mutex());
    owner_guard_table()[this].assert_on_violation = on;
}

uint64_t GameSession::live_read_violations() const {
    std::lock_guard<std::mutex> lock(owner_guard_mutex());
    const auto& tbl = owner_guard_table();
    const auto it = tbl.find(this);
    return it == tbl.end() ? 0u : it->second.violations;
}

void GameSession::reset_live_read_violations() {
    std::lock_guard<std::mutex> lock(owner_guard_mutex());
    auto& tbl = owner_guard_table();
    if (const auto it = tbl.find(this); it != tbl.end()) it->second.violations = 0;
}

void GameSession::check_live_read() const {
    const bool in_pres = t_presentation_guard_depth > 0;
    if (!in_pres && owner_guard_active_count().load(std::memory_order_acquire) == 0) return;
    bool should_assert = false;
    {
        std::lock_guard<std::mutex> lock(owner_guard_mutex());
        auto& tbl = owner_guard_table();
        const auto it = tbl.find(this);
        const bool foreign = it != tbl.end() && it->second.bound && it->second.owner_tid != std::this_thread::get_id();
        if (foreign || in_pres) {
            OwnerGuardEntry& e = (it != tbl.end()) ? it->second : tbl[this];
            ++e.violations;
            should_assert = e.assert_on_violation;
        }
    }
    if (should_assert) {
        assert(false && "Live GameSession read from presentation scope or foreign thread (#1920)");
    }
}

bool GameSession::battle_at_start() const { return in_battle() && battle()->frame() == 0; }

const galactic::GalacticSim* GameSession::galaxy() const {
    check_live_read();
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
    // Pre-warm all Lua script bytes in RAM once per Vfs in parallel so mid-game ObjectScript / AI plan / story loads
    // never stall T5.gmm_update, ai.goals.end_pass, or tac.ai on cold loose mod files (pure read cache; bit-identical).
    if (d.vfs && js_) {
        std::vector<std::string> scripts = d.vfs->list("Data\\Scripts\\**.lua");
        std::vector<std::string> lc = d.vfs->list("Data\\Scripts\\**.lc");
        scripts.insert(scripts.end(), std::make_move_iterator(lc.begin()), std::make_move_iterator(lc.end()));
        d.vfs->preload_files(scripts, jobs::make_parallel_for(*js_));
    }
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
    local_player_ = 0;
    for (size_t p = 0; p < setup_.players.size(); ++p)
        if (setup_.players[p].human) {
            local_player_ = static_cast<int32_t>(p);
            break;
        }
    // A2: every non-human playable faction with an AIPlayerType becomes an AI player (difficulty from the menu).
    bool use_ai = false;
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
    bool human_has_ai = false;  // an AI object that gives no orders: battle scripts evaluate the galaxy's perceptions with it
    ai::GalacticAiConfig gcfg;
    if (spec_.galactic_ai && d.ai && !spec_.attract) {  // OI host: the attract demo's galaxy only stages the battle
        gcfg.difficulties = d.ai->difficulties;
        gcfg.log_decisions = spec_.ai_decision_log;
        gcfg.contrast = &d.crules.contrast;
        gcfg.story_campaign = spec_.kind == SessionKind::Campaign && spec_.story;
        // mcx8 t07 Game.InterventionsEnabled (AI_GALACTIC_TOKENS §4): the advanced game options set the "options changed"
        // settings flag; with random events off the token is 0.0 and Disable_Interventions_Template turns interventions off.
        gcfg.interventions_enabled = spec_.interventions_enabled();
        gcfg.ai_uses_fog_galactic = d.db.constants().shared.ai_uses_fog_of_war_galactic.value_or(gcfg.ai_uses_fog_galactic);  // GameConstants::shared (shipped False)
        // Spread mod FreeStore UnitServiceRate sweeps across AI factions (1.5 s apart) and across execution ticks (32 units/tick).
        gcfg.free_store_stagger_frames = 45;
        gcfg.free_store_unit_batch = 32;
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
            if (ps.faction >= d.rules.factions.size() || d.rules.factions[ps.faction].is_neutral) continue;
            if (ps.human) {  // 0x291d80 -> 0x2886d0 [H]: every type but "Human" gives its player an AI, the human too
                if (static_cast<int32_t>(p) == local_player_)
                    human_has_ai = control && d.ai->defs.find_player(ai::campaign_ai_type(*control, {}, d.rules.factions[ps.faction].name, false));
                continue;
            }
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
        if (spec_.kind == SessionKind::Campaign) ts->campaign_ai_types = ai_types_;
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
    bo.has_galactic_ai = [this, human_has_ai](int32_t p) { return p == local_player_ ? human_has_ai : galactic_ai_->is_ai_player(p); };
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
        // #1908: bind the pinned, immutable story text source before assemble_session starts story plots or restores a save.
        if (story_text_lookup_) host.set_story_text_lookup(story_text_lookup_);
        // ref5 t04 (MCX8_BINDINGS_OBJECTS §"Ship names"): GameConstants ShipNameTextFiles, read through the session's files;
        // the attract demo names nothing.
        if (const auto ship_lists = d.db.constants().get_all("ShipNameTextFiles"); !ship_lists.empty() && d.files && !spec_.attract) {
            auto names = std::make_unique<sim::ShipNames>();
            const FileProvider* fp = d.files.get();
            names->load(ship_lists, d.types,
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
#ifdef ALAMO_SIM_HAVE_ANIM
    // Preload galactic animation models in parallel at campaign start so spawning new units/structures/heroes mid-campaign
    // never stalls T5.anim with cold loose-file .ALO/.ALA reads. Preserves exact first-use stats and CRCs (#109).
    if (anim_ && js_ && spec_.kind == SessionKind::Campaign) {
        std::vector<objects::TypeIndex> gal_types(d.types.size());
        for (size_t i = 0; i < d.types.size(); ++i) gal_types[i] = static_cast<objects::TypeIndex>(i);
        anim_->preload(gal_types, objects::ModeKind::Galactic, jobs::make_parallel_for(*js_));
    }
#endif
    started_ = true;
    if (!loading_) publish_diagnostics();
    return true;
}

void GameSession::publish_diagnostics(uint64_t previous_mode) const {
    if (previous_mode != active_mode_instance()) {
        using Status = diagnostics::SessionStatus;
        const auto status = spec_.attract ? Status::Demo : port_stats_.cheated ? Status::Cheated : Status::Clean;
        if (in_battle()) {
            const auto& map = spec_.kind == SessionKind::Skirmish ? spec_.skirmish_map : battle()->request().map;
            diagnostics::set_session(this, spec_.seed, battle()->is_space() ? "space" : "land", map, status);
        } else {
            diagnostics::set_session(this, spec_.seed, "galactic", spec_.campaign, status);
        }
    }
    log::publish_tick(host_->frame());
    if (previous_mode == 0 && log::FileSession::active()) log::infof("session", "seed %u", spec_.seed);
}

bool GameSession::pause_for_story() {
    if (!submit_pause(true, true).ok()) return false;
    if (scripted_prompt(*data_, neutralize_rows())) dialog_.resume_on_pick = true;
    return true;
}

bool GameSession::galaxy_held_by_other() const {
    return pauses_galaxy() && galaxy()->pause_count() > (pause_.galaxy ? 1 : 0);
}

commands::SubmitResult GameSession::submit_pause(bool pause, bool story) {
#ifdef ALAMO_GAME_HAVE_UI
    if (!host_ || pause == pause_requested()) return {commands::RejectReason::NotAllowed};
    const bool galaxy_pause = pauses_galaxy() && !pause_.stopped;
    // [H] The player cannot pause a galaxy that something else holds (0x31f870). A story reward can (0x456970: 0x52, 0x61).
    if (pause && !story && galaxy_held_by_other()) return {commands::RejectReason::NotAllowed};
    set_fast_forward(false);  // OI host: every pause / unpause clears fast mode (legacy docs/re/MAIN_LOOP.md §1.5)
    if (!pause) dialog_.resume_on_pick = false;
    if (galaxy_pause) {
        const commands::SubmitResult r = submit(ui::pause_event(pause, story ? ui::PauseScope::GalaxyStory : ui::PauseScope::Galaxy));
        if (r.ok()) pause_.galaxy_wanted = pause;
        return r;
    }
    if (!pause) {
        pause_.stopped = pause_.pending = false;  // ticks resume now; the resume entry drains on the next tick (stream record)
        return submit(ui::pause_event(false));
    }
    const commands::SubmitResult r = submit(ui::pause_event(true));
    pause_.pending = r.ok();
    return r;
#else
    (void)pause;
    (void)story;
    return {commands::RejectReason::NotAllowed};
#endif
}

bool GameSession::set_paused(bool pause) { return submit_pause(pause).ok(); }

// The pause command on the campaign map, live and in a replay.
void GameSession::pause_galaxy(bool pause, bool story) {
    sim::GalacticMode* g = host_->galactic_mode();
    if (pause && !story && galaxy_held_by_other()) {
        pause_.galaxy_wanted = false;  // a battle prompt came first
    } else if (g && pause != pause_.galaxy) {
        if (pause) g->push_pause();
        else g->pop_pause();
        pause_.galaxy = pause;
    }
}

bool GameSession::single_step_tick() {
    if (!host_ || replay_ || !pause_.stopped) return false;
    const uint64_t previous_mode = active_mode_instance();
    if (!host_->tick_once()) return false;
    ++ticks_;
    after_tick(previous_mode);
    return true;
}

uint64_t GameSession::active_mode_instance() const {
    if (!started_ || !host_) return 0;
    const uint64_t battle_seq = battles_ ? static_cast<uint64_t>(battles_->battles_fought()) + 1u : 1u;
    return in_battle() ? (battle_seq * 2u - 1u) : (battle_seq * 2u);
}

void GameSession::set_story_text_lookup(std::function<bool(std::string_view id, std::string& out)> fn) {
    story_text_lookup_ = std::move(fn);
    if (host_) host_->set_story_text_lookup(story_text_lookup_);
}

#ifdef ALAMO_DEV_TOOLS
bool GameSession::advance_replay_to(uint64_t target) {
    if (!host_ || !replay_) return false;
    while (host_->frame() < target)
        if (!tick()) return false;
    return host_->frame() == target && host_->pipeline().replay_failures() == 0;
}
#endif

bool GameSession::tick() {
    if (pause_.stopped && !replay_) return false;
    const uint64_t previous_mode = active_mode_instance();
    if (!host_ || !host_->tick_once()) return false;
    if (pause_.stopped) pause_.pending = false;
    ++ticks_;
    after_tick(previous_mode);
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
    if (!host_ || (pause_.stopped && !replay_)) return false;
    const uint64_t previous_mode = active_mode_instance();
    const bool t = host_->loop_iteration(now_ms);
    if (pause_.stopped) pause_.pending = false;
    if (t) {
        ++ticks_;
        after_tick(previous_mode);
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

commands::SubmitResult GameSession::submit_battle_choice(galactic::BattleChoice choice) {
    if (!battle_choice_pending()) return {commands::RejectReason::NotAllowed, 0, 0};
    const commands::SubmitResult r = submit(battle_choice_event(choice));
    choice_sent_ = r.ok();
    return r;
}

bool GameSession::choose_battle(galactic::BattleChoice choice) { return submit_battle_choice(choice).ok(); }

bool GameSession::linked_banner_pending() const { return battles_ && battles_->linked_banner_up() && !banner_sent_; }

const sim::CampaignBattles::LinkedRecord* GameSession::linked_banner_record() const {
    return linked_banner_pending() ? battles_->linked_record() : nullptr;
}

commands::SubmitResult GameSession::submit_begin_linked() {
    if (!linked_banner_pending()) return {commands::RejectReason::NotAllowed, 0, 0};
    commands::EventData ev(commands::EventType::ResumeGame);
    ev.set("flag", 0u);  // Begin (CampaignBattles::resume_game -> linked_begin while the banner is up)
    const commands::SubmitResult r = submit(std::move(ev));
    banner_sent_ = r.ok();
    return r;
}

bool GameSession::begin_linked() { return submit_begin_linked().ok(); }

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

commands::SubmitResult GameSession::submit_fleet_cohesion(bool tight) {
    fleet_cohesion_ = tight;
    if (!host_ || replay_ || !battle()) return {commands::RejectReason::NotAllowed};
    const commands::SubmitResult r = submit(fleet_cohesion_event(tight));
    fleet_cohesion_sent_ = r.ok();
    return r;
}

bool GameSession::set_fleet_cohesion(bool tight) { return submit_fleet_cohesion(tight).ok(); }
// L1/S4 wave 1: story UI notification through the command stream (port_event applies it).
bool GameSession::notify_story_ui(const sim::StoryUiNotification& n) {
    return host_ && host_->story() && submit(story_ui_event(n)).ok();
}

bool GameSession::story_esc() {
    sim::StorySession* story = host_ ? host_->story() : nullptr;
    return story && story->esc_goes_to_story() && submit(story_esc_event()).ok();
}

// --- P4 host: galactic special abilities (SpecialAbility 13) and their dialogs ---
void GameSession::close_special_dialog() {
    dialog_open_ = false;
    if (dialog_.resume_on_pick) set_paused(false);
}

bool GameSession::submit_special(commands::EventData ev) {
    if (!host_ || galaxy_held_by_other()) return false;  // a paused galaxy drops the answer: the dialog stays open
    if (dialog_.resume_on_pick) set_paused(false);
    if (!submit(std::move(ev)).ok()) return false;
    close_special_dialog();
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

// GenericPopup spawns a caption (possibly overridden), then <event>_BODY, then the choices.
bool scripted_prompt(const GameData& data, std::span<const galactic::NeutralizeCandidate> rows) {
    return rows.size() > 2 && rows[1].type < data.rules.types.size() &&
           ascii_iends_with(data.rules.types[rows[1].type].name, "_BODY");
}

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

void GameSession::after_tick(uint64_t previous_mode) {
    publish_diagnostics(previous_mode);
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
                // fast-forward button reset; legacy docs/re/MCX6_T05_CINEMATIC_BINDINGS.md §5). The HUD reads the effective speed each frame.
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
    if (sub == commands::port_subtype::kCheat) {
        if (!local || !apply_cheat(ev.bytes_view("data"))) return R::NotAllowed;
        if (!port_stats_.cheated) {
            port_stats_.cheated = true;
            publish_diagnostics();
        }
        return R::None;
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
    const auto pause = ui::read_pause_event(ev);
    if (!pause) return R::Unhandled;
    if (!local) return R::NotAllowed;
    if (pause->scope != ui::PauseScope::Ticks) pause_galaxy(pause->pause, pause->scope == ui::PauseScope::GalaxyStory);
    else if (!replay_) pause_.stopped = pause->pause;  // a choice may resume before the queued pause has drained
    ++pause_events_;
    return R::None;
#else
    return R::Unhandled;
#endif
}
// --- end P4 host ---

// The orders that return without effect while the galactic pause counter is up (0x5af260, 0x3c4460, 0x48ff50, special
// abilities 0x4b4d70 [H]). Refused here, so that the HUD keeps an open ability dialog.
static bool dropped_while_paused(commands::EventType type) {
    using E = commands::EventType;
    return type == E::FleetManagement || type == E::MoveObjectToObject || type == E::MoveThroughObjects || type == E::Invade ||
           type == E::SpecialAbility;
}

commands::SubmitResult GameSession::submit(commands::EventData ev) {
    if (pause_requested() && !in_battle() && dropped_while_paused(ev.type())) return {commands::RejectReason::NotAllowed};
    ++submits_;
    return host_->submit(static_cast<uint8_t>(local_player_), std::move(ev));
}

}  // namespace alamo::game
