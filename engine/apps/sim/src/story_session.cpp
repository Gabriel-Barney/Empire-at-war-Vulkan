#include "alamo/sim/story_session.hpp"
#include "alamo/sim/story_rewards.hpp"
#include "story_random_story.hpp"  // mcx6 RANDOM_STORY
#include "story_session_records.hpp"  // #151: the save / CRC field lists

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <map>
#include <span>

#include "alamo/commands/pipeline.hpp"  // INVADE_PLANET
#include "alamo/core/ascii.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/data/values.hpp"  // #51 t03 lightning_block_table
#include "alamo/data/xml.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/lua/gc_schedule.hpp"  // OPT2 t04
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/script_remaining.hpp"  // Int-final: attach_global_values
#include "alamo/lua/script_save.hpp"       // story.lua v4 script blocks
#include "alamo/lua/story_model.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/save_session.hpp"  // N1: write_system
#include "alamo/objects/type_remap.hpp"
#if defined(ALAMO_LUA_PLAYERS)
#include "alamo/lua/players.hpp"
#endif

#include <lua.h>

namespace alamo::sim {

namespace {

// Whether a galactic stream event reaches the story. Not: a TSW planet destruction (value 1: battle plots only, §7),
// and #330's SpecialPresented (presentation only, no story event).
bool story_visible(const galactic::GalacticEvent& e) {
    if (e.kind == galactic::GalacticEventKind::PlanetDestroyed && e.value == 1) return false;
    return e.kind != galactic::GalacticEventKind::SpecialPresented && e.kind != galactic::GalacticEventKind::LandInvade;  // #999
}

int32_t to_int(std::string_view s, int32_t fallback) {
    s = ascii_trim(s);
    if (s.empty()) return fallback;
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-' || s[0] == '+') {
        neg = s[0] == '-';
        i = 1;
    }
    if (i >= s.size()) return fallback;
    int64_t v = 0;
    for (; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') break;  // "2.0" -> 2
        v = v * 10 + (s[i] - '0');
        if (v > 0x7FFFFFFF) return fallback;
    }
    return static_cast<int32_t>(neg ? -v : v);
}

// Event / reward parameter i as text ("" when absent).
std::string param_text(const std::vector<lua::StoryParam>& v, size_t i) {
    return i < v.size() ? std::string(ascii_trim(v[i].text)) : std::string();
}

std::string join_params(const std::vector<lua::StoryParam>& v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) s += '|';
        s += param_text(v, i);
    }
    return s + "]";
}

const char* corruption_name(int32_t type) {
    // GE 1.3 [M] index <-> name.
    static const char* const kNames[] = {"INTIMIDATION",    "PIRACY",  "KIDNAPPING",   "RACKETEERING",
                                         "CORRUPT_MILITIA", "BRIBERY", "BLACK_MARKET", "BONDED_CITIZENS"};
    return type >= 0 && type < 8 ? kNames[type] : "NONE";
}

constexpr double kDefaultServiceRate = 0.2;  // PGStateMachine Base_Definitions: ServiceRate = 0.2

// The galactic rules' type index `ty` names the same type in the object type database (they share one
// index space when the rules were extracted from it; hand-made test rules may not).
bool same_type(const objects::GameObjectTypes& types, const galactic::GalacticRules& rules, uint32_t ty) {
    return ty < rules.types.size() && ty < types.raw().type_count() && ascii_iequals(types.name(ty), rules.types[ty].name);
}

// Wave 2b: player -> faction index (StoryModel::faction_of; FILTER_* compare factions, legacy docs/re/SCRIPT_GAPS.md §4.5).
std::function<int32_t(int32_t)> faction_resolver(const galactic::GalacticSim& sim) {
    const galactic::GalacticSim* s = &sim;
    return [s](int32_t p) -> int32_t {
        if (p < 0 || static_cast<size_t>(p) >= s->players().size()) return -1;
        const uint32_t f = s->players()[static_cast<size_t>(p)].faction;
        return f < s->rules().factions.size() ? static_cast<int32_t>(f) : -1;
    };
}

std::string type_name_of(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    return t < types.raw().type_count() ? std::string(types.name(t)) : std::string();
}

// Named hero type names of a type (wave 1 rule): the type itself and its Company_Units members.
std::vector<std::string> hero_names(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    std::vector<std::string> out;
    if (t >= types.raw().type_count()) return out;
    if (types.get(t, objects::tags::Is_Named_Hero)) out.push_back(type_name_of(types, t));
    for (const objects::TypeIndex m : types.get_type_refs(t, objects::tags::Company_Units))
        if (m != objects::kNone && m < types.raw().type_count() && types.get(m, objects::tags::Is_Named_Hero))
            out.push_back(type_name_of(types, m));
    return out;
}

double dist3(Vec3 a, Vec3 b) {
    const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
    const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
    const double dz = static_cast<double>(a.z) - static_cast<double>(b.z);
    return dmath::sqrt(dx * dx + dy * dy + dz * dz);
}

}  // namespace

// ------------------------------------------------------------------------------------------------ data
struct StorySession::Script {
    uint32_t plot = 0;
    std::string name;
    std::unique_ptr<lua::LuaVm> vm;
    double rate = kDefaultServiceRate;
    double last_service = 0.0;
    bool serviced = false;
    size_t errors_seen = 0;
    bool from_save = false;  // #954: made by name for a load, nothing run; read_scripts fills it (ScriptLoad::FromSave)
};

struct StorySession::Families {
#if defined(ALAMO_LUA_PLAYERS)
    lua::LuaPlayerWorld players;
#endif
    lua::ObjectBridge bridge;
    lua::PresentationLog presentation;
    // the galactic mode's plot table over the galactic sets' models in load order (legacy docs/re/STORY.md §2.4: Get_Story_Plot,
    // STORY_ELEMENT, TRIGGER_EVENT and Lua Story_Event reach every player's plots). Outlives the sets' VMs.
    lua::StoryTable table;
};

struct StorySession::Set {
    int32_t player = -1;
    uint32_t number = 0;  // plot set number in the log (galactic: index; tactical: after the galactic ones)
    std::string file;
    std::string sandbox_plot;  // #1214: the sandbox plot this tactical set holds after `file`'s plots ("" = none)
    lua::StoryModel model;
    std::vector<Script> scripts;
    size_t fired_seen = 0;
    bool credits_seen = false;  // ACCUMULATE stand-in: credits at the last poll
    float last_credits = 0.0f;
};

// Wave 2a: the last battle begun (begin_battle), for the INVASION_BOUNCED routing. (WIN/LOSE_BATTLES read the
// orbit record instead; the snapshot's CategoryMask list and base flag went, a version 6 save still carries them.)
struct StorySession::Battle {
    PlanetIndex planet = kInvalidPlanet;
    int32_t kind = 0;  // 1 land, 2 space (the S10 battle events' value)
    int32_t attacker = -1, defender = -1;
    std::vector<std::pair<int32_t, std::string>> names;  // (owner, type name) per unit and team member, request order
};

// Wave 2a: the attached tactical story of a running battle.
struct StorySession::Tactical {
    struct Pending {
        StoryTrigger trigger;
        TacticalStoryEvent kind = TacticalStoryEvent::Count;
        int32_t owner = -1;
        std::string target;
        double distance = -1.0;
        std::vector<std::string> heroes;  // Destroyed: hero type names (DEFEAT_HERO)
        bool has_position = false;        // wave 2b: UnitCommanded destination
        double x = 0.0, y = 0.0, z = 0.0;
    };
    std::unique_ptr<Set> set;  // nullptr: no tactical plots for this battle
    objects::ObjectStore* store = nullptr;
    lua::ObjectBridge* bridge = nullptr;
    std::unique_ptr<lua::ObjectBridge> own_bridge;
    uint64_t start_frame = 0;
    double spf = 1.0 / 30.0;
    std::function<bool(int32_t, bool)> side_destroyed;
    std::function<bool(int32_t, double, double, double)> fog_point_visible;  // wave 2b hooks (fog agent)
    std::function<bool(int32_t, int32_t)> fog_object_visible;
    std::vector<Pending> pending;
    // mcx4 t09 (MCX4_GAL2_RE_ANSWERS Q5): the sandbox plot's spawner objectives (SET_SANDBOX_OBJECTIVES builder 0x32bd10)
    // of a campaign land battle, run here without the sandbox plot files: armed by begin_battle, built at story time
    // 2 s, one entry per hostile spawner type. Saved with the tactical story (v9).
    bool sandbox = false, sandbox_built = false;
    int32_t sandbox_player = -1;
    std::vector<objects::TypeIndex> sandbox_types;
    std::vector<uint8_t> sandbox_paid;
};

std::string StoryTrigger::text() const {
    std::string s = "T " + std::to_string(frame) + " " + std::to_string(index) + " " + kind;
    auto add = [&s](const char* key, const std::string& v) {
        if (!v.empty()) s += std::string(" ") + key + "=" + v;
    };
    add("player", faction);
    add("other", other_faction);
    add("planet", planet);
    add("to", other_planet);
    add("type", type);
    if (event.object != 0) s += " object=" + std::to_string(event.object);
    if (event.fleet != galactic::kNoFleet) s += " fleet=" + std::to_string(event.fleet);
    if (event.kind != galactic::GalacticEventKind::Count) s += " value=" + std::to_string(event.value);
    if (!units.empty()) {
        s += " units=";
        for (size_t i = 0; i < units.size(); ++i) s += (i ? "," : "") + units[i];
    }
    if (event.kind != galactic::GalacticEventKind::Count) s += " gframe=" + std::to_string(event.frame);
    return s;
}

std::string StoryLogEntry::text() const {
    return "F " + std::to_string(frame) + " " + std::to_string(plot_set) + ":" + std::to_string(sequence) + " " + plot +
           " " + event + " " + type + " " + params + " reward=" + reward + " via=" + via;
}

std::vector<StoryPlotSet> campaign_plot_sets(const data::CampaignDef& campaign, const galactic::GalacticSim& sim) {
    // q6 t03 (legacy docs/re/STORY.md §2.1 [H], TheStoryMode::Load_Plots): every plot set goes into the mode's one plot table in this
    // order: Rebel_Story_Name, Empire_Story_Name, Underworld_Story_Name (the campaign's three fields), each only when that
    // faction's player exists, then every <Story_Name> "Faction, plot file" pair in list order (campaign field type 0x1b,
    // as Thrawn's Revenge writes it; a faction may get several sets). [port] a pair whose faction has no player is
    // skipped; the player of a faction is its first player in the player list.
    const auto players = sim.players();
    auto player_of = [&](std::string_view faction) -> int32_t {
        for (size_t p = 0; p < players.size(); ++p) {
            const uint32_t f = players[p].faction;
            if (f < sim.rules().factions.size() && ascii_iequals(sim.rules().factions[f].name, faction)) return static_cast<int32_t>(p);
        }
        return -1;
    };
    std::vector<StoryPlotSet> out;
    // #724: Load_Plots 0x28dbe0 gives the campaign's Rebel_ / Empire_ / Underworld_Story_Name (+0x48 / +0x68 / +0x88) to
    // the player of the faction named by GameConstants Good_ / Evil_ / Corrupt_Side_Name (singleton 0x140b15800
    // +0x12e0 / +0x1320 / +0x1360, docs/re/HOLOCRON_CHART_PLAYERS.md "The three names" [H]). [port] A constant the data
    // leaves out keeps FoC's name (REBEL / EMPIRE / UNDERWORLD).
    const galactic::EconomyConstants& k = sim.rules().constants;
    struct Side {
        const char* field;
        const std::string* name;
        const char* fallback;
    };
    // [name-ok: retail campaign fields Rebel_ / Empire_ / Underworld_Story_Name and FoC's GameConstants side names,
    // legacy docs/re/STORY.md §2 "One plot table"]
    // ledger: consumes GameConstants.Corrupt_Side_Name
    const Side sides[] = {{"Rebel_Story_Name", &k.good_side_name, "Rebel"},
                          {"Empire_Story_Name", &k.evil_side_name, "Empire"},
                          {"Underworld_Story_Name", &k.corrupt_side_name, "Underworld"}};
    for (const Side& side : sides) {
        const int32_t player = player_of(side.name->empty() ? std::string_view(side.fallback) : std::string_view(*side.name));
        if (player < 0) continue;
        const std::string_view tag = side.field;
        for (const auto& [t, v] : campaign.raw)
            if (ascii_iequals(t, tag) && !ascii_trim(v).empty()) {
                out.push_back({player, std::string(ascii_trim(v))});
                break;
            }
    }
    for (const std::string_view list : campaign.raw_values("Story_Name")) {
        std::vector<std::string_view> items;
        for (size_t at = 0; at <= list.size();) {
            const size_t comma = std::min(list.find(',', at), list.size());
            if (const std::string_view item = ascii_trim(list.substr(at, comma - at)); !item.empty()) items.push_back(item);
            at = comma + 1;
        }
        for (size_t i = 0; i + 1 < items.size(); i += 2)
            if (const int32_t player = player_of(items[i]); player >= 0) out.push_back({player, std::string(items[i + 1])});
    }
    return out;
}

// --------------------------------------------------------------------------------------------- session
StorySession::StorySession(galactic::GalacticSim& sim, objects::ObjectStore& store, const objects::GameObjectTypes& types,
                           GameRandom& rng)
    : sim_(&sim), store_(&store), types_(&types), rng_(&rng), lua_(std::make_unique<Families>()) {
    // mcx4 t07 (MCX4_RE_ANSWERS_GALACTIC Q7.6): the global lock +0x41 starts as the campaign's Is_Autoresolve_Allowed false
    // (0x28dbe0 at L14); DISABLE / ENABLE_AUTORESOLVE rewrite it later. A loaded story save restores its own value.
    autoresolve_disabled_ = sim.campaign_autoresolve_disabled();
#if defined(ALAMO_LUA_PLAYERS)
    lua_->players.attach_galactic(sim_);
    lua::LuaPlayerWorld* world = &lua_->players;
    lua_->bridge.is_enemy = [world](int32_t a, int32_t b) {
        return world->valid(a) && world->valid(b) && world->relation(a, b) == lua::PlayerRelation::Enemy;
    };
#endif
    // A2k t12 (legacy docs/re/A2K_T07_STORY_LOAD_RE.md §4): every spawn_unit creation (story spawn rewards, Lua Spawn_Unit, AI
    // HIJACK_UNIT) raises CONSTRUCT inside the creating call. The sim may outlive this session: a stale hook does nothing.
    self_ = std::make_shared<StorySession*>(this);
    sim.set_spawn_hook([w = std::weak_ptr<StorySession*>(self_)](int32_t, PlanetIndex planet, uint32_t type) {
        if (const auto p = w.lock(); p && *p) (*p)->dispatch_construct(planet, type, (*p)->planet_owner(planet));
    });
    // Story VMs run on the galactic store, whose ownership / membership the GalacticSim keeps (wave 1).
    galactic::GalacticSim* gs = sim_;
    // #65 t05: the Death Star's contested-space check reads the object's Set_Check_Contested_Space bit, which lives in this
    // session's script state (stored inverted; an object no script touched keeps the default, set). A stale hook
    // answers set (checked). [port] The galactic AI VMs have no object bridge, so their Set_Check_Contested_Space does
    // not reach it (no shipped AI script calls it).
    sim.set_contested_check_hook([w = std::weak_ptr<StorySession*>(self_), gs](objects::ObjectHandle h) {
        const auto p = w.lock();
        if (!p || !*p) return true;
        const lua::ScriptObjectState* s = (*p)->lua_->bridge.find_state(gs->store().id(h));
        return s == nullptr || !s->contested_check_off;
    });
    lua_->bridge.change_owner = [gs](objects::ObjectHandle h, int32_t owner) { return gs->change_owner(h, owner); };
    lua_->bridge.container_of = [gs](objects::ObjectHandle h) { return gs->container_of(h); };
    lua_->bridge.contents_of = [gs](objects::ObjectHandle h) { return gs->contents_of(h); };
    lua_->bridge.destroy_object = [gs](objects::ObjectHandle h) { return gs->destroy_object(h); };
    // the Lua finders' representative type (in the port model the store type of every galactic object).
    lua_->bridge.representative_type = [gs](objects::ObjectHandle h) {
        const uint32_t t = gs->representative_type(h);
        return t == galactic::kNoIndex ? objects::kNone : static_cast<objects::TypeIndex>(t);
    };
    // BlockOnCommand(fleet.Move_To(planet)) waits until the fleet has stopped (arrived, stopped short or gone:
    // merged into a fleet in orbit, destroyed). [inferred] from the shipped story scripts, which test
    // fleet.Get_Planet_Location() == target right after the block (Story_Campaign_Underworld.lua Empire_Attack /
    // rebel retaliation, then Invade()), and from the task-force Move_To's MovementBlockStatus, which ends at arrival
    // (AI_GALACTIC §2.5). Other orders (and objects that are not fleets) still finish at once (PROVISIONAL default,
    // object_bridge.hpp). Without this, Invade() ran while the fleet was in hyperspace and was dropped (S10 PROBE A).
    lua_->bridge.order_finished = [gs](objects::ObjectId id, uint32_t) {
        const uint32_t f = gs->fleet_of(gs->store().find(id));
        return f == galactic::kNoFleet || !gs->fleets()[f].alive || !gs->fleets()[f].moving;
    };
}

std::string_view story_ui_event_name(StoryUiEvent e) {
    static constexpr std::string_view kNames[] = {"SelectUnit",  "SelectPlanet", "ZoomIntoPlanet", "ZoomOutPlanet",
                                                  "ClickGui",    "SpeechDone",   "MovieDone",      "Generic",
                                                  "MissionLost", "BuyBlackMarket", "GalacticSabotage", "OpenCorruption"};
    const auto i = static_cast<size_t>(e);
    return i < std::size(kNames) ? kNames[i] : std::string_view("?");
}
std::string_view story_ui_event_type(StoryUiEvent e) {
    static constexpr std::string_view kTypes[] = {
        "STORY_SELECT_UNIT", "STORY_SELECT_PLANET", "STORY_ZOOM_INTO_PLANET", "STORY_ZOOM_OUT_PLANET",
        "STORY_CLICK_GUI",   "STORY_SPEECH_DONE",   "STORY_MOVIE_DONE",       "STORY_GENERIC",
        "STORY_MISSION_LOST", "STORY_BUY_BLACK_MARKET", "STORY_GALACTIC_SABOTAGE", "STORY_OPEN_CORRUPTION"};
    const auto i = static_cast<size_t>(e);
    return i < std::size(kTypes) ? kTypes[i] : std::string_view();
}

void StorySession::sync_gates() { sim_->set_story_gates(gates_); }

// Queued UI notification as a trigger: kind "Ui<Kind>", type = the dispatched name (resolved now: the
// object's type name, a planet's type name), planet = planet type name, faction = acting player.
void StorySession::notify_ui(const StoryUiNotification& n) {
    if (story_ui_event_type(n.kind).empty()) return;
    // --- P4 lua (L1P4_LUA_GAPS 2 / 2.5): BUY_BLACK_MARKET is raised by the host's black-market buy handler at click
    // time (name = item Name, every plot set, route()); GALACTIC_SABOTAGE comes from the galactic stream
    // (GalacticSabotage, notifications()), so its UI kind is ignored (no double fire).
    if (n.kind == StoryUiEvent::GalacticSabotage) return;
    // --- end P4 lua ---
    // L1/S4 wave 1 (tactical, header): battle-screen SELECT_UNIT / CLICK_GUI / SPEECH_DONE -> the tactical plot set
    // (notify_tactical: the object resolved in the battle's store); only SPEECH_DONE also continues to the galactic sets.
    if (n.tactical) {
        TacticalStoryEvent k = TacticalStoryEvent::Count;
        if (n.kind == StoryUiEvent::SelectUnit) k = TacticalStoryEvent::SelectUnit;
        else if (n.kind == StoryUiEvent::ClickGui) k = TacticalStoryEvent::ClickGui;
        else if (n.kind == StoryUiEvent::SpeechDone) k = TacticalStoryEvent::SpeechDone;
        else if (n.kind == StoryUiEvent::Generic) k = TacticalStoryEvent::Generic;  // the battle plot set hears it too
        const bool attached = tactical_ && tactical_->set && (n.player < 0 || n.player == tactical_->set->player);
        if (attached && k != TacticalStoryEvent::Count) {
            TacticalStoryNotification tn;
            tn.kind = k;
            if (k == TacticalStoryEvent::SelectUnit) {
                tn.object = n.object;  // name = its type, filter owner = its owner (notify_tactical)
            } else {
                tn.player = n.player;
                tn.name = n.name;
            }
            notify_tactical(tn);
        }
        if (n.kind == StoryUiEvent::SelectUnit || n.kind == StoryUiEvent::ClickGui) return;  // battle-store id / tactical HUD
    }
    StoryTrigger t;
    t.kind = "Ui" + std::string(story_ui_event_name(n.kind));
    t.event.player = n.player;
    t.event.object = n.object;
    t.event.kind = galactic::GalacticEventKind::Count;
    t.event.value = static_cast<int32_t>(n.kind);
    t.faction = faction_name(n.player);
    const objects::ObjectHandle h = n.object != 0 ? store_->find(n.object) : objects::ObjectHandle{};
    const bool live = h && store_->alive(h);
    const PlanetIndex row = live ? sim_->planet_of(h) : kInvalidPlanet;
    if (row != kInvalidPlanet) t.planet = planet_type_name(row);
    if (!n.name.empty()) {
        t.type = n.name;
    } else if (row != kInvalidPlanet) {
        t.type = t.planet;
    } else if (live && store_->type(h) < sim_->rules().types.size()) {
        t.type = sim_->rules().types[store_->type(h)].name;
    }
    if (!live) t.event.object = 0;
    t.event.other_player = live ? store_->owner(h) : -1;  // owner of the object (SELECT_UNIT filter)
    pending_ui_.push_back(std::move(t));
}

// Type names of a unit for the evaluators: its own type, then its Company_Units members (wave 1).
void StorySession::add_unit_names(objects::ObjectHandle h, std::vector<std::string>& out) const {
    if (!sim_->store().exists(h)) return;
    const auto ty = static_cast<uint32_t>(sim_->store().type(h));
    if (ty >= sim_->rules().types.size()) return;
    out.push_back(sim_->rules().types[ty].name);
    if (same_type(*types_, sim_->rules(), ty))
        for (const objects::TypeIndex m : types_->get_type_refs(ty, objects::tags::Company_Units))
            if (m != objects::kNone && m < sim_->rules().types.size()) out.push_back(sim_->rules().types[m].name);
}

// [port poll] planets whose destroyed flag went up since the last service -> "PlanetDestroyed" triggers
// (GalacticSim::set_destroyed emits no stream event). The first call only records the flags.
void StorySession::poll_planets(std::vector<StoryTrigger>& batch) {
    const auto planets = sim_->planets();
    if (!destroyed_init_) {
        destroyed_init_ = true;
        destroyed_seen_.assign(planets.size(), 0);
        for (size_t i = 0; i < planets.size(); ++i) destroyed_seen_[i] = planets[i].destroyed ? 1 : 0;
        return;
    }
    destroyed_seen_.resize(planets.size(), 0);
    const auto& names = sim_->map().planets.name;
    for (size_t i = 0; i < planets.size(); ++i) {
        const uint8_t now = planets[i].destroyed ? 1 : 0;
        if (now == destroyed_seen_[i]) continue;
        destroyed_seen_[i] = now;
        if (!now || !planets[i].is_planet) continue;
        StoryTrigger t;
        t.kind = "PlanetDestroyed";
        t.event.kind = galactic::GalacticEventKind::Count;
        t.event.planet = static_cast<PlanetIndex>(i);
        t.event.player = planets[i].owner;
        if (i < names.size()) t.planet = names[i];
        t.faction = faction_name(planets[i].owner);
        batch.push_back(std::move(t));
    }
}

StorySession::~StorySession() {
    *self_ = nullptr;  // the sim's spawn hook stops here
    tactical_.reset();  // VMs before the families (and the bridge) they point to
    sets_.clear();
}

void StorySession::set_command_pipeline(commands::CommandPipeline* pipeline) {
    lua_->bridge.pipeline = pipeline;
    if (tactical_ && tactical_->own_bridge) tactical_->own_bridge->pipeline = pipeline;
}
lua::PresentationLog* StorySession::presentation() { return &lua_->presentation; }
lua::ObjectBridge* StorySession::object_bridge() { return &lua_->bridge; }
lua::StoryTable* StorySession::galactic_story_table() { return &lua_->table; }
lua::StoryModel* StorySession::first_story_model() { return sets_.empty() ? nullptr : &sets_.front()->model; }
lua::LuaPlayerWorld* StorySession::player_world() {
#if defined(ALAMO_LUA_PLAYERS)
    return &lua_->players;
#else
    return nullptr;
#endif
}

const lua::StoryModel& StorySession::model(size_t set) const { return sets_.at(set)->model; }
lua::StoryModel& StorySession::model(size_t set) { return sets_.at(set)->model; }
const lua::StoryHolocron* StorySession::holocron() const {
    if (!sets_.empty()) return &sets_.front()->model.holocron();
    return tactical_ && tactical_->set ? &tactical_->set->model.holocron() : nullptr;
}
void StorySession::mark_holocron_read(size_t index) {
    if (!sets_.empty()) sets_.front()->model.holocron().mark_read(index);
    else if (tactical_ && tactical_->set) tactical_->set->model.holocron().mark_read(index);
}
int32_t StorySession::plot_set_player(size_t set) const { return sets_.at(set)->player; }
size_t StorySession::script_count() const {
    size_t n = 0;
    for (const auto& s : sets_) n += s->scripts.size();
    return n;
}

std::string StorySession::faction_name(int32_t player) const {
    if (player < 0 || static_cast<size_t>(player) >= sim_->players().size()) return {};
    const uint32_t f = sim_->players()[static_cast<size_t>(player)].faction;
    return f < sim_->rules().factions.size() ? sim_->rules().factions[f].name : std::string();
}

void StorySession::lua_note(const Script& sc, std::string_view what) {
    lua_messages_.push_back(std::to_string(frame_) + " " + sc.name + ": " + std::string(what));
}

std::map<std::string, uint32_t> lightning_block_table(const FileProvider& files) {
    std::map<std::string, uint32_t> out;
    std::vector<uint8_t> xml;
    if (!files.read("Data\\XML\\LightningEffectTypes.xml", xml)) return out;
    const data::XmlDocument doc = data::XmlDocument::parse(std::span<const uint8_t>(xml), "LightningEffectTypes.xml");
    if (!doc.ok()) return out;
    for (data::XmlNode e = doc.root().first_child(); e; e = e.next_sibling()) {
        if (!ascii_iequals(e.name(), "LightningEffect")) continue;
        std::string_view name = e.attribute("Name");
        if (name.empty()) name = e.attribute("name");
        if (name.empty()) continue;
        auto text = [&e](std::string_view tag) -> std::string_view {
            for (data::XmlNode c = e.first_child(); c; c = c.next_sibling())
                if (ascii_iequals(c.name(), tag)) return c.text_trimmed();
            return {};
        };
        auto num = [&text](std::string_view tag, float fallback) { return data::parse_float(text(tag)).value_or(fallback); };
        // The render library's defaults (render::LightningStyle) for a missing tag. Number_Bolts is an integer: a C prefix
        // parse (docs/MODS.md "Tag ledger and value semantics": "2.7" is 2).
        const std::string_view bolts_text = text("Number_Bolts");
        const int32_t bolts = bolts_text.empty() ? 1 : data::parse_int_prefix(bolts_text).value_or(0);
        out[ascii_upper(name)] = lua::lightning_block_frames(bolts, num("Bolt_Creation_Interval_Min", 0.0f),
                                                             num("Bolt_Creation_Interval_Max", 0.1f), num("Fadeout_Time_Max", 1.0f),
                                                             data::parse_bool_or(text("Replace_Faded"), false));
    }
    return out;
}

bool StorySession::start(const StoryStart& st, std::vector<std::string>* diagnostics) {
    files_ = st.files;
    global_values_ = st.global_values;  // Int-final
    auto note =[diagnostics](std::string m) {
        if (diagnostics) diagnostics->push_back(std::move(m));
    };
    if (!files_) {
        note("story: no file provider");
        return false;
    }
    // #51 t03: Play_Lightning_Effect blocks for the effect's data-driven length (the default for a name the data lacks).
    lightning_frames_ = lightning_block_table(*files_);
    lua_->presentation.config().lightning_frames_of = [this](std::string_view effect) -> uint32_t {
        const auto it = lightning_frames_.find(ascii_upper(effect));
        return it != lightning_frames_.end() ? it->second : lua_->presentation.config().lightning_frames;
    };
    // the starting forces as the galaxy was built (before any plot script runs Base_Definitions).
    const std::vector<LoadConstruct> forces = starting_forces();
    for (const StoryPlotSet& ps : st.plot_sets) {
        auto set = std::make_unique<Set>();
        set->player = ps.player;
        set->number = static_cast<uint32_t>(sets_.size());
        set->file = ps.plots_file;
        std::string err;
        if (!set->model.load_plots(*files_, ps.plots_file, &err)) {
            note("story: " + err);
            return false;
        }
        for (const std::string& w : set->model.warnings()) note("story " + ps.plots_file + ": " + w);
        if (!sets_.empty()) {
            set->model.share_flags(sets_.front()->model);     // one global flag table (legacy docs/re/STORY.md §0)
            set->model.share_holocron(sets_.front()->model);  // one holocron list (GALACTIC_DIALOGS §2.8)
        }
        set->model.set_player(ps.player);
        set->model.faction_of = faction_resolver(*sim_);        // wave 2b: FILTER_* compare factions
        set->model.text_lookup = text_lookup_;                  // Lua Add_Dialog_Text (the game's text table)
        Set* raw = set.get();
        // Rewards the model leaves to the game, applied synchronously at Fire step 5 (legacy docs/re/STORY.md §6.1).
        set->model.on_reward = [this, raw](uint32_t, uint32_t, const std::string& type,
                                           const std::vector<lua::StoryParam>& params) {
            std::vector<std::string> rp;
            for (size_t i = 0; i < params.size(); ++i) rp.push_back(param_text(params, i));
            apply_reward(*raw, type, rp);
        };
        sets_.push_back(std::move(set));
    }
    // q6 t03 (legacy docs/re/STORY.md §2.4): one plot table for the galactic mode, every player's plot set in load order. A plot listed
    // again by a later set replaces the earlier one (StoryPlot::in_table), whose script is then not started [port].
    std::vector<lua::StoryModel*> models;
    for (const auto& s : sets_) models.push_back(&s->model);
    lua_->table.assign(std::move(models));
    for (size_t si = 0; st.lua && si < sets_.size(); ++si) {
        Set& s = *sets_[si];
        for (uint32_t p = 0; p < s.model.plot_count(); ++p) {
            const std::string& script = s.model.plot(p).lua_script;
            if (script.empty() || !s.model.plot(p).in_table) continue;
            Script sc;
            sc.plot = p;
            sc.name = script;
            lua::LuaHost host;
            host.store = store_;
            host.types = types_;
            host.rng = rng_;
            host.files = files_;
            host.campaign = true;
            lua::LuaVmOptions opt;
            opt.script_name = script;
            sc.vm = std::make_unique<lua::LuaVm>(host, opt);
            lua::attach_story(*sc.vm, &s.model);
            lua::attach_story_table(*sc.vm, &lua_->table);  // q6 t03
#if defined(ALAMO_LUA_PLAYERS)
            lua::attach_player_world(*sc.vm, &lua_->players);
#endif
            lua::attach_object_bridge(*sc.vm, &lua_->bridge);
            lua::attach_presentation(*sc.vm, &lua_->presentation);
            if (global_values_) lua::attach_global_values(*sc.vm, global_values_);  // Int-final
            std::string err;
            ++script_runs_;
            if (!sc.vm->require(script, &err)) lua_note(sc, "require: " + err);
            else if (++script_runs_, !sc.vm->call("Base_Definitions", &err)) lua_note(sc, "Base_Definitions: " + err);
            ++script_runs_;
            if (sc.vm->create_thread("main") < 0) lua_note(sc, "no main()");
            s.model.set_script_vm(p, sc.vm.get());  // Story_Event_Trigger synchronously at Fire (§1.5)
            s.scripts.push_back(std::move(sc));
            collect(si, "load");  // Story_Event calls from Definitions (none in the shipped scripts)
            start_threads_at_load(s, static_cast<uint32_t>(si), s.scripts.back(), seconds_);
        }
    }
    load_pass(forces);
    return true;
}

// A2i t01 (legacy docs/re/A2I_T01_FRAME_ORDER.md §1, §6): retail's campaign load sets every player's starting tech level after the plots
// are loaded (L10, PlayerList order), and Player::Set_Tech_Level raises STORY_TECH_LEVEL synchronously, so the tech-level
// events (HotM: Empire_Enters_Tech_01..03 -> Spawn_Piett, the Rebel hero spawns) and their STORY_TRIGGER dependants fire
// during the load, before tick 1. Mode frame 0 / time 0, not paused; rewards through on_reward -> apply_reward (the T9
// code). The tech level is read per player at its turn (an earlier player's SET_TECH_LEVEL reward is seen).
// a2j t05 (legacy docs/re/A2J_T05_STORY_LOAD.md; A2I_T01 §2 L8, §3.3, §6 "Related differences"): first the starting forces' CONSTRUCT /
// CONSTRUCT_LEVEL (retail raises them inside the creation path 0x400b40 during L8, with the plots already loaded, so before
// L10's tech pass). A2k t12 (legacy docs/re/A2K_T07_STORY_LOAD_RE.md §1, §5): at L8 no planet has its owner yet (0x3fa160 sets it after
// all starting forces), so the CONSTRUCT filter judges every starting force as built on a neutral planet. A SPAWN_HERO /
// UNIQUE_UNIT reward's objects raise CONSTRUCT inside the reward call (spawn hook), filtered on the planet's owner.
// After each step the galactic events the load rewards raised are routed at once (route_load_events), not at T9 of tick 1.
void StorySession::load_pass(const std::vector<LoadConstruct>& forces) {
    frame_ = 0;
    seconds_ = 0.0;
    for (const auto& s : sets_) s->model.set_clock(0, 0.0, false);
    for (const LoadConstruct& c : forces) dispatch_construct(c.planet, c.type, sim_->neutral_player());
    collect_all("load:construct");
    route_load_events();
    const size_t players = sim_->players().size();
    for (size_t p = 0; p < players; ++p)
        for (size_t si = 0; si < sets_.size(); ++si) {
            if (sets_[si]->player != static_cast<int32_t>(p)) continue;
            lua::StoryNotification n;
            n.value = sim_->players()[p].tech_level;
            sets_[si]->model.dispatch("STORY_TECH_LEVEL", n);
            collect_all("load");  // the reward spawns' CONSTRUCT may fire events of any plot set
            route_load_events();
        }
}

// The galactic objects the galaxy build created (starting forces): every live unit / structure / starbase that sits at a
// planet (starbase, ground structures, surface, orbit fleets). A2k t12 (legacy docs/re/A2K_T07_STORY_LOAD_RE.md §1): retail's L8 walks the
// planets in <Locations> order (= PlanetIndex order) and, per planet, the <Starting_Forces> entries in file order; the port
// creates GalacticSetup::forces in entry order (ObjectStore::all_objects keeps it), so a stable sort by planet gives the
// same order. A starbase replaced by a later starting-force starbase on the same planet is gone and raises nothing here.
std::vector<StorySession::LoadConstruct> StorySession::starting_forces() const {
    std::vector<LoadConstruct> out;
    const objects::ObjectStore& st = sim_->store();
    const auto planets = sim_->planets();
    const auto& types = sim_->rules().types;
    constexpr PlanetIndex kNowhere = kInvalidPlanet;
    std::vector<PlanetIndex> where(st.capacity(), kNowhere);
    auto put = [&](objects::ObjectHandle h, PlanetIndex p) {
        if (st.alive(h) && h.slot() < where.size()) where[h.slot()] = p;
    };
    for (PlanetIndex i = 0; i < planets.size(); ++i) {
        const galactic::PlanetState& p = planets[i];
        put(p.starbase, i);
        for (const objects::ObjectHandle h : p.structures) put(h, i);
        for (const objects::ObjectHandle h : p.surface) put(h, i);
    }
    for (const galactic::FleetState& f : sim_->fleets())
        if (f.alive)
            for (const objects::ObjectHandle h : f.contents) put(h, f.planet);
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.alive(h) || h.slot() >= where.size() || where[h.slot()] == kNowhere) continue;
        const auto ty = static_cast<uint32_t>(st.type(h));
        if (ty >= types.size()) continue;
        out.push_back({where[h.slot()], ty});
    }
    std::stable_sort(out.begin(), out.end(), [](const LoadConstruct& x, const LoadConstruct& y) { return x.planet < y.planet; });
    return out;
}

int32_t StorySession::planet_owner(PlanetIndex planet) const {
    return planet < sim_->planets().size() ? sim_->planets()[planet].owner : galactic::kNoPlayer;
}

// A2k t12 (legacy docs/re/A2K_T07_STORY_LOAD_RE.md §3, §5; 0x326cd0): CONSTRUCT with no player scope, judged by the planet's owner
// `owner` (never the creating player); then CONSTRUCT_LEVEL only for a starbase type (DUMMY_STAR_BASE; the port creates
// no ground-base type, and 0x5B raises nothing), carrying the type's Base_Level, not the planet's level. A ground
// structure raises CONSTRUCT only.
void StorySession::construct_notifications(int32_t owner, PlanetIndex planet, uint32_t type,
                                           std::vector<std::pair<std::string, lua::StoryNotification>>& out) const {
    lua::StoryNotification n;
    n.owner = owner;
    n.owner_neutral = owner < 0 || owner == sim_->neutral_player();  // owner -1 resolves to the neutral faction
    n.planet = planet_type_name(planet);
    if (type < sim_->rules().types.size()) n.name = sim_->rules().types[type].name;
    n.has_object = true;  // the planet
    out.emplace_back("STORY_CONSTRUCT", n);
    if (type < sim_->rules().types.size() && planet < sim_->planets().size() &&
        sim_->rules().types[type].kind == galactic::UnitKind::StarBase) {
        lua::StoryNotification lv = n;
        lv.category = 1;  // SPACE
        lv.value = sim_->rules().types[type].base_level;
        out.emplace_back("STORY_CONSTRUCT_LEVEL", lv);
    }
}

// Unscoped like the ProductionCompleted route: every galactic plot set in set order, CONSTRUCT then CONSTRUCT_LEVEL.
// Nothing is collected here (a reward's nested call must not log the firing event under another cause).
void StorySession::dispatch_construct(PlanetIndex planet, uint32_t type, int32_t owner) {
    std::vector<std::pair<std::string, lua::StoryNotification>> list;
    construct_notifications(owner, planet, type, list);
    for (size_t si = 0; si < sets_.size(); ++si)
        for (const auto& [name, n] : list) sets_[si]->model.dispatch(name, n);
}

void StorySession::collect_all(std::string_view via) {
    for (size_t si = 0; si < sets_.size(); ++si) collect(si, via);
}

// The T9 drain rounds (service()) at load: what the load rewards (and plot scripts' Base_Definitions) raised, translated
// and routed now with frame 0, until the stream stays empty (at most kMaxRounds). No poll / host / UI triggers here.
void StorySession::route_load_events() {
    for (int round = 0; round < kMaxRounds; ++round) {
        scratch_.clear();
        sim_->drain_events(scratch_);
        if (scratch_.empty()) break;
        if (drain_tap_) drain_tap_(round + 1, scratch_);  // [port] a tap set before the load sees them as later rounds
        std::vector<StoryTrigger> batch;
        batch.reserve(scratch_.size());
        for (const galactic::GalacticEvent& e : scratch_)
            if (story_visible(e)) batch.push_back(translate(e));
        for (StoryTrigger& t : batch) {
            t.frame = frame_;
            t.index = static_cast<uint32_t>(triggers_.size());
            lines_.push_back(t.text());
            triggers_.push_back(t);
            route(triggers_.back());
        }
    }
}

void StorySession::host_event(StoryHostEvent e, uint64_t frame) {
    StoryTrigger t;
    t.frame = frame;
    t.kind = e == StoryHostEvent::TacticalStarted ? "TacticalStarted" : "TacticalEnded";
    pending_host_.push_back(std::move(t));
}

StoryTrigger StorySession::translate(const galactic::GalacticEvent& e) const {
    using K = galactic::GalacticEventKind;
    StoryTrigger t;
    t.event = e;
    t.kind = std::string(galactic::galactic_event_name(e.kind));
    const auto& names = sim_->map().planets.name;
    if (e.planet < names.size()) t.planet = names[e.planet];
    if (e.other_planet < names.size()) t.other_planet = names[e.other_planet];
    if (e.type < sim_->rules().types.size()) t.type = sim_->rules().types[e.type].name;
    t.faction = faction_name(e.player);
    if (e.kind == K::PlanetOwnerChanged || e.kind == K::BattleWon || e.kind == K::BattleLost)
        t.other_faction = faction_name(e.other_player);
    if (e.kind == K::CorruptionChanged) t.type = corruption_name(e.value);
    if (e.kind == K::FleetArrived || e.kind == K::FleetDeparted || e.kind == K::FleetBounced) {
        // Contents now; a fleet merged on arrival is gone: use the owner's fleets in orbit there [inferred].
        std::vector<uint32_t> fleets;
        if (e.fleet < sim_->fleets().size() && sim_->fleets()[e.fleet].alive) fleets.push_back(e.fleet);
        else if (e.planet < names.size()) fleets = sim_->fleets_at(e.planet, e.player);
        for (uint32_t f : fleets)
            for (objects::ObjectHandle h : sim_->fleets()[f].contents)
                if (sim_->store().exists(h)) {
                    const uint32_t ty = static_cast<uint32_t>(sim_->store().type(h));
                    if (ty < sim_->rules().types.size()) t.units.push_back(sim_->rules().types[ty].name);
                }
    }
    return t;
}

std::string StorySession::planet_type_name(uint32_t planet) const {
    if (planet >= sim_->planets().size()) return {};
    const uint32_t t = sim_->planets()[planet].type;
    if (t < sim_->rules().types.size()) return sim_->rules().types[t].name;
    const auto& names = sim_->map().planets.name;
    return planet < names.size() ? names[planet] : std::string();
}

// Galactic event -> the story notifications the original raises for it (legacy docs/re/STORY.md §5 dispatch rows;
// [port] where the doc gives no dispatcher). Planets are named by their TYPE name (CONQUER dispatch:
// "name = conquered planet's type name"); FoC map planet names are the planet type names.
std::vector<std::pair<std::string, lua::StoryNotification>> StorySession::notifications(const StoryTrigger& t) const {
    using K = galactic::GalacticEventKind;
    std::vector<std::pair<std::string, lua::StoryNotification>> out;
    const galactic::GalacticEvent& e = t.event;
    if (t.kind == "TacticalStarted" || t.kind == "TacticalEnded") return out;  // SPACE/LAND_TACTICAL: no source yet
    lua::StoryNotification n;
    n.owner = e.player;
    n.owner_neutral = e.player >= 0 && e.player == sim_->neutral_player();
    n.planet = planet_type_name(e.planet);
    if (t.kind == "PlanetDestroyed") {  // wave 1 poll: Enter family, planet = its type name
        n.has_object = true;
        n.no_fleet = true;  // no fleet comes with it [M]
        orbit_names(e.planet, n.orbit_units);
        out.emplace_back("STORY_PLANET_DESTROYED", n);
        return out;
    }
    if (t.kind.rfind("Ui", 0) == 0) {  // wave 1 UI notification (notify_ui)
        const auto kind = static_cast<StoryUiEvent>(e.value);
        n.name = t.type;
        n.planet = t.planet;
        n.owner = e.other_player;
        n.owner_neutral = e.other_player >= 0 && e.other_player == sim_->neutral_player();
        switch (kind) {
            case StoryUiEvent::SelectUnit: n.has_object = e.object != 0; break;
            case StoryUiEvent::SelectPlanet:
            case StoryUiEvent::ZoomIntoPlanet:
            case StoryUiEvent::ZoomOutPlanet:
            case StoryUiEvent::MovieDone:
                if (!n.name.empty()) n.params.push_back(lua::StoryParam::of_text(n.name));  // generic rule, Param1
                break;
            default: break;  // String family: Param1 empty or names n.name
        }
        out.emplace_back(std::string(story_ui_event_type(kind)), n);
        return out;
    }
    // Unit lists for the evaluators: each unit's type, then its Company_Units members [inferred].
    auto expand = [this](std::vector<std::string>& v) {
        std::vector<std::string> all;
        for (const std::string& u : v) {
            all.push_back(u);
            const uint32_t ty = sim_->rules().find_type(u);
            if (same_type(*types_, sim_->rules(), ty))
                for (const objects::TypeIndex m : types_->get_type_refs(ty, objects::tags::Company_Units))
                    if (m != objects::kNone && m < sim_->rules().types.size()) all.push_back(sim_->rules().types[m].name);
        }
        v = std::move(all);
    };
    n.units = t.units;
    expand(n.units);
    switch (e.kind) {
        case K::PlanetOwnerChanged:
            n.name = n.planet;
            n.has_object = true;  // the planet; filter = its new owner
            out.emplace_back("STORY_CONQUER", n);
            out.emplace_back("STORY_CONQUER_COUNT", n);
            break;
        case K::ProductionCompleted:
            // filtered on the planet's owner now (the stream is routed at the start of T9, after the creation;
            // retail raises it inside the creation) [port].
            construct_notifications(planet_owner(e.planet), e.planet, e.type, out);
            break;
        case K::FleetArrived:
        case K::FleetBounced: {
            if (e.kind == K::FleetArrived && e.value == galactic::kArrivePassThrough) break;  // [port] stopping arrivals only
            n.has_object = true;
            // the Enter-family fleet fields; the fleets are translate()'s (the same T9: the stream is routed as
            // it is drained).
            std::vector<uint32_t> fleets;
            if (e.fleet < sim_->fleets().size() && sim_->fleets()[e.fleet].alive) fleets.push_back(e.fleet);
            else if (e.planet < sim_->planets().size()) fleets = sim_->fleets_at(e.planet, e.player);
            enter_fleet(n, fleets, e.player);
            orbit_names(e.planet, n.orbit_units);
            if (e.kind == K::FleetBounced) {
                out.emplace_back("STORY_FLEET_BOUNCED", n);
                break;
            }
            out.emplace_back("STORY_ENTER", n);
            out.emplace_back("STORY_MOVE", n);
            break;
        }
        case K::UnitsLanded: {
            // The landed units: the last `value` surface units of the player at the planet [port] (invade
            // appends them in landing order; the stream is routed at the start of the next T9).
            n.has_object = true;
            if (e.planet < sim_->planets().size() && e.value > 0) {
                std::vector<objects::ObjectHandle> mine;
                for (const objects::ObjectHandle u : sim_->planets()[e.planet].surface)
                    if (sim_->store().alive(u) && sim_->store().owner(u) == e.player) mine.push_back(u);
                const size_t k = std::min(mine.size(), static_cast<size_t>(e.value));
                for (size_t i = mine.size() - k; i < mine.size(); ++i) add_unit_names(mine[i], n.units);
                n.fleet_direct = static_cast<int32_t>(k);  // the landed units stand for the fleet [port]
            }
            orbit_names(e.planet, n.orbit_units);
            out.emplace_back("STORY_LAND_ON", n);
            out.emplace_back("STORY_DEPLOY", n);  // wave 1: hero / team deployed to the surface (MOVE rule)
            break;
        }
        // #252: a Ground_Activated apply raises LAND_ON (2) and DEPLOY (0xC) for the hero S at the planet X (0x3284c0;
        // legacy docs/re/P4_SIM_SYSTEMS.md §2.3 step 6 and §6.4, legacy docs/re/GALAB_ABILITIES_RE.md §1 step 4 and §7.6
        // step 6 [H]). The galactic sim emits SpecialApplied at exactly those points (special_apply, apply_neutralize),
        // before Neutralize_Hero's HeroNeutralized. [port] The payload mirrors UnitsLanded: the hero's type (the event's
        // `type`, read at the apply, so a hero that leaves at once still counts) and its Company_Units stand for a one-object
        // fleet.
        case K::SpecialApplied:
            n.has_object = true;
            if (!t.type.empty()) {
                n.units = {t.type};
                expand(n.units);
                n.fleet_direct = 1;
            }
            orbit_names(e.planet, n.orbit_units);
            out.emplace_back("STORY_LAND_ON", n);
            out.emplace_back("STORY_DEPLOY", n);
            break;
        case K::ObjectDestroyed: {
            n.name = t.type;
            n.has_object = true;
            // Wave 2b (legacy docs/re/SCRIPT_GAPS.md §4.5): DESTROY only for objects inside a container chain reaching a planet;
            // data2 = that planet (Param2 planet list, the filter tests the planet's owner).
            if (e.planet < sim_->planets().size()) {
                lua::StoryNotification d = n;
                d.has_planet = true;
                d.planet_owner = sim_->planets()[e.planet].owner;
                d.planet_owner_neutral = d.planet_owner >= 0 && d.planet_owner == sim_->neutral_player();
                out.emplace_back("STORY_DESTROY", d);
            }
            // wave 1: a named hero (or a team carrying one) -> STORY_DEFEAT_HERO per hero type name; not for an
            // auto-resolve kill (value 1: retail's Die skips 0x3a01f0, MCX4_GAL2_RE_ANSWERS Q4).
            if (e.value != 1 && same_type(*types_, sim_->rules(), e.type)) {
                std::vector<std::string> heroes;
                auto hero = [this](objects::TypeIndex ty) { return types_->get(ty, objects::tags::Is_Named_Hero); };
                if (hero(static_cast<objects::TypeIndex>(e.type))) heroes.push_back(t.type);
                for (const objects::TypeIndex m : types_->get_type_refs(static_cast<objects::TypeIndex>(e.type), objects::tags::Company_Units))
                    if (m != objects::kNone && m < sim_->rules().types.size() && hero(m)) heroes.push_back(sim_->rules().types[m].name);
                for (const std::string& h : heroes) {
                    lua::StoryNotification d = n;
                    d.name = h;
                    out.emplace_back("STORY_DEFEAT_HERO", d);
                }
            }
            break;
        }
        case K::CorruptionChanged:
            n.name = t.type;  // corruption type name
            n.value = e.value;  // wave 2b: the corruption type (§4.7 vf3 compares it with the Param2 keyword)
            out.emplace_back("STORY_CORRUPTION_CHANGED", n);
            break;
        // the timed corruption transition began -> STORY_GENERIC "increase_corruption" / "decrease_corruption"
        // (retail wrappers 0x3f6810 / 0x3f6770, GRC 4.3); routed like StoryUiEvent::Generic (String family, every plot set).
        case K::CorruptionStarted:
            n.name = e.value != 0 ? "increase_corruption" : "decrease_corruption";
            out.emplace_back("STORY_GENERIC", n);
            break;
        // S10 battle results (BattleWon / BattleLost / BattleRetreat, posted by the conflict manager); routed
        // player-scoped (route()): the winner's / loser's / retreating player's plot sets only [inferred].
        // RETREAT: Retreat class, generic rule with Param1 = the planet's type name [inferred].
        // WIN/LOSE_BATTLES (legacy docs/re/STORY.md §5): the location = the event's value (1 land / 2 space) and the orbit
        // record's two Ship_Class lists with the local player (record_battle_composition; the dispatch itself passes
        // no composition), for fought and auto-resolved battles alike.
        case K::BattleWon:
        case K::BattleLost: {
            n.has_object = true;
            n.location = e.value;
            n.local_classes = comp_local_;
            n.other_classes = comp_other_;
            n.local_player = sim_->local_player();
            const bool snap = battle_ && battle_->planet == e.planet && battle_->kind == e.value;
            out.emplace_back(e.kind == K::BattleWon ? "STORY_WIN_BATTLES" : "STORY_LOSE_BATTLES", n);
            // INVASION_BOUNCED [inferred]: a land battle lost by the invader (the snapshot's attacker; without a
            // snapshot, a loser that did not own the planet at the previous service). Enter family.
            if (e.kind == K::BattleLost && e.value == 1 && e.player >= 0) {
                bool invader = false;
                if (snap) invader = battle_->attacker == e.player;
                else if (e.planet < owner_seen_.size()) invader = owner_seen_[e.planet] != e.player;
                if (invader) {
                    lua::StoryNotification b;
                    b.owner = e.player;
                    b.owner_neutral = n.owner_neutral;
                    b.planet = n.planet;
                    b.has_object = true;
                    if (snap)
                        for (const auto& [owner, name] : battle_->names)
                            if (owner == e.player) b.units.push_back(name);
                    b.fleet_direct = static_cast<int32_t>(b.units.size());  // mcx6 t03 [port]
                    orbit_names(e.planet, b.orbit_units);
                    out.emplace_back("STORY_INVASION_BOUNCED", b);
                }
            }
            break;
        }
        case K::BattleRetreat:
            out.emplace_back("STORY_GENERIC", [&] { lua::StoryNotification g = n; g.name = "retreat_complete"; return g; }());  // STY1 t03
            n.name = n.planet;
            n.params.push_back(lua::StoryParam::of_text(n.planet));
            out.emplace_back("STORY_RETREAT", n);
            break;
        // --- P4 lua (P4_SIM_SYSTEMS 1.4 / 2.4, legacy docs/re/STORY.md String class: Param1 empty or names `name`) ---
        // BUY_BLACK_MARKET 0x38 is not derived from the executed BlackMarketPurchase: the dialog raises it at click time
        // (L1P4_LUA_GAPS 2.1), so the host sends StoryUiEvent::BuyBlackMarket from its buy handler.
        // GALACTIC_SABOTAGE 0x39: the command executor and the SABOTAGE_STRUCTURE reward, structure type name; every plot
        // set (L1P4_LUA_GAPS 2.5, route()).
        case K::GalacticSabotage:
            n.name = t.type;
            out.emplace_back("STORY_GALACTIC_SABOTAGE", n);
            break;
        // --- end P4 lua ---
        // #65 t02: Neutralize_Hero's executor 0x616740 raises STORY_GENERIC "hero_neutralized" for any player's neutralize
        // and the siphon entry alike (legacy docs/re/STY1_GENERIC_AUTOSAVE.md §2, legacy docs/re/GALAB_ABILITIES_RE.md
        // §7.6 step 6 [H]). Its LAND_ON / DEPLOY story call comes first (the SpecialApplied the sim emits before this
        // event, #252). Every plot set (route()), like increase / decrease_corruption and retreat_complete.
        case K::HeroNeutralized:
            n.name = "hero_neutralized";
            out.emplace_back("STORY_GENERIC", n);
            break;
        default: break;
    }
    return out;
}

void StorySession::route(const StoryTrigger& t) {
    const auto list = notifications(t);
    // Player-scoped dispatches (legacy docs/re/STORY.md 1.3: the optional player argument): the S10 battle results go to
    // the winning / losing / retreating player's plot sets only. The UI notifications pass no player in retail
    // (0x32e5f0 (mgr, type, 0, ...) for SELECT_PLANET 0x1a, ZOOM_INTO / OUT 0x1b / 0x1c, CLICK_GUI 0x1d (0x32e9b0),
    // SPEECH_DONE 0x1e, GENERIC 0x21, SELECT_UNIT 0x24, MISSION_LOST 0x32, BUY_BLACK_MARKET 0x38, GALACTIC_SABOTAGE 0x39,
    // OPEN_CORRUPTION 0x3c [H]) -> every plot set. Thrawn's Revenge hangs its build filter clicks
    // (GCUtilityHandleClicks.xml) on the Independent_Forces plot set, not the human's.
    using K = galactic::GalacticEventKind;
    const bool battle = t.event.kind == K::BattleWon || t.event.kind == K::BattleLost || t.event.kind == K::BattleRetreat;
    const bool scoped = battle && t.event.player >= 0;
    for (size_t si = 0; si < sets_.size(); ++si) {
        if (scoped && sets_[si]->player != t.event.player) continue;
        for (const auto& [type, n] : list) {
            sets_[si]->model.dispatch(type, n);
            collect(si, "trigger:" + t.kind + "#" + std::to_string(t.index));
        }
    }
}

// Player-scoped game notifications the galactic sim has no event for [port]: TECH_LEVEL every T9 with the
// plot set's tech level, ACCUMULATE when its credits changed.
void StorySession::poll(size_t si) {
    Set& s = *sets_[si];
    if (s.player < 0 || static_cast<size_t>(s.player) >= sim_->players().size()) return;
    lua::StoryNotification n;
    n.value = sim_->players()[static_cast<size_t>(s.player)].tech_level;
    s.model.dispatch("STORY_TECH_LEVEL", n);
    collect(si, "poll");
    s.model.dispatch("STORY_BEGIN_ERA", n);  // wave 1: same BeginEra evaluator (legacy docs/re/STORY.md 0.1 / 5)
    collect(si, "poll");
    const float credits = sim_->credits(s.player);
    if (!s.credits_seen || credits != s.last_credits) {
        s.credits_seen = true;
        s.last_credits = credits;
        lua::StoryNotification a;
        a.value = static_cast<double>(credits);
        s.model.dispatch("STORY_ACCUMULATE", a);
        collect(si, "poll");
    }
}

// Story reward INVADE_PLANET 0x45f5c0 (A1_READINGS §31.6). Nothing when the planet is friendly to the plot's player.
// Otherwise the first ground unit (a galactic land transport) among the direct contents of the fleets in orbit that are
// friendly to the plot's player (orbit order, content order) whose type name, upper-cased, equals `company` exactly
// (no filter when empty; a mismatch is logged) goes alone into one Invade event issued as the LOCAL player, not the plot's
// player. The galactic executor (0x48ff50) then applies its pause / linked-battle gates and lands the unit only when the
// local player owns it, so an AI plot's reward does nothing. [port] The event runs on the direct path at this frame (the
// original queues it for the next command step, before the next tick); the combatant test (vf+0x138) is the unit kind.
void StorySession::invade_planet_reward(int32_t plot_player, PlanetIndex planet, const std::string& company) {
    const auto friendly = [this, plot_player](int32_t owner) { return owner >= 0 && sim_->allied(owner, plot_player); };
    const galactic::PlanetState& ps = sim_->planets()[planet];
    if (friendly(ps.owner)) return;
    const objects::ObjectStore& store = sim_->store();
    for (const uint32_t f : ps.orbit) {
        const galactic::FleetState& fl = sim_->fleets()[f];
        if (!fl.alive || !friendly(fl.owner)) continue;
        for (const objects::ObjectHandle u : fl.contents) {
            if (!store.alive(u) || sim_->rules().types[store.type(u)].kind != galactic::UnitKind::GroundUnit) continue;
            std::string name = sim_->rules().types[store.type(u)].name;
            ascii_upper_in_place(name);
            if (!company.empty() && name != company) {
                lua_messages_.push_back(std::to_string(frame_) + " story: INVADE PLANET - " + name + " does not match " + company);
                continue;
            }
            const int32_t issuer = sim_->local_player();
            if (issuer < 0 || issuer > 0xFF) return;  // the galactic sim's player ids are uint8_t (refuse, never truncate)
            commands::EventData ev(commands::EventType::Invade);
            ev.set("planet", static_cast<uint32_t>(store.id(ps.object)));
            ev.set_ids("units", {static_cast<uint32_t>(store.id(u))});
            gates_.script_invade = true;  // the story's own invasion is not refused by its invasion locks
            sync_gates();
            if (lua_->bridge.pipeline)
                lua_->bridge.pipeline->execute_direct(frame_, static_cast<uint16_t>(issuer), commands::CommandSource::Script, ev);
            else
                sim_->execute(static_cast<uint8_t>(issuer), ev);
            gates_.script_invade = false;
            sync_gates();
            return;
        }
    }
}

// the rewards the session applies, one handler per Reward_Type name (story_rewards.hpp: the Session rows; the
// coverage test fails for a Session row without one). Names are unique, so the table order is not a dispatch order. The STY1
// families' handlers are in story_rewards_apply.cpp.
std::span<const StorySession::RewardHandler> StorySession::reward_handlers() {
    static constexpr RewardHandler kHandlers[] = {
        {"SET_TECH_LEVEL", &StorySession::reward_set_tech_level},
        {"CREDITS", &StorySession::reward_credits},
        {"LINK_TACTICAL", &StorySession::reward_link_tactical},
        {"ENABLE_FOW", &StorySession::reward_enable_fow},
        {"SWITCH_CONTROL", &StorySession::reward_switch_control},
        {"ENABLE_VICTORY", &StorySession::reward_enable_victory},
        {"VICTORY", &StorySession::reward_enable_victory},
        {"SET_TACTICAL_MAP", &StorySession::reward_set_tactical_map},
        {"GIVE_BLACK_MARKET", &StorySession::reward_give_black_market},
        {"SABOTAGE_STRUCTURE", &StorySession::reward_sabotage_structure},
        {"INVADE_PLANET", &StorySession::reward_invade_planet},
        {"LOCK_UNIT", &StorySession::reward_lock_unit},
        {"BUILDABLE_UNIT", &StorySession::reward_buildable_unit},
        {"ENABLE_BUILDABLE", &StorySession::reward_enable_buildable},
        {"REMOVE_CORRUPTION", &StorySession::reward_remove_corruption},
        {"REVEAL_PLANET", &StorySession::reward_reveal_planet},
        {"REVEAL_ALL_PLANETS", &StorySession::reward_reveal_all_planets},
        {"ENABLE_GALACTIC_REVEAL", &StorySession::reward_enable_galactic_reveal},
        {"SET_PLANET_VISIBILITY_LEVEL", &StorySession::reward_set_planet_visibility_level},
        {"DISABLE_BUILDABLE", &StorySession::reward_disable_buildable},
        {"UNIQUE_UNIT", &StorySession::reward_unique_unit},
        {"SPAWN_HERO", &StorySession::reward_unique_unit},
        {"SET_MAX_TECH_LEVEL", &StorySession::reward_set_max_tech_level},
        {"DISABLE_AUTORESOLVE", &StorySession::reward_disable_autoresolve},
        {"ENABLE_AUTORESOLVE", &StorySession::reward_disable_autoresolve},
        {"RESTRICT_AUTORESOLVE", &StorySession::reward_restrict_autoresolve},
        {"TRIGGER_AI", &StorySession::reward_trigger_ai},
        {"PICK_PLANET", &StorySession::reward_pick_planet},
        {"RANDOM_STORY", &StorySession::reward_random_story},
        {"SET_PLANET_RESTRICTED", &StorySession::reward_set_planet_restricted},
        {"PLANET_FACTION", &StorySession::reward_planet_faction},
        {"FORCE_RESPAWN", &StorySession::reward_force_respawn},
        {"REMOVE_UNIT", &StorySession::reward_remove_unit},
        {"NEW_POWER_FOR_ALL", &StorySession::reward_new_power_for_all},
        {"REMOVE_POWER_FROM_ALL", &StorySession::reward_new_power_for_all},
        {"MOVE_FLEET", &StorySession::reward_move_fleet},
        {"DISABLE_DIRECT_INVASION", &StorySession::reward_disable_direct_invasion},
        {"ENABLE_DIRECT_INVASION", &StorySession::reward_disable_direct_invasion},
        {"SET_PLANET_SPAWN", &StorySession::reward_set_planet_spawn},
        {"SET_WEATHER", &StorySession::reward_set_weather},
        {"SWITCH_SIDES", &StorySession::reward_switch_sides},
        {"STATISTIC_CHANGE", &StorySession::reward_statistic_change},
        {"FORCE_RETREAT", &StorySession::reward_force_retreat},
        {"SET_HEALTH", &StorySession::reward_force_retreat},
        {"SET_SPAWN", &StorySession::reward_force_retreat},
        {"DISABLE_SPECIAL_STRUCTURE", &StorySession::reward_force_retreat},
        {"LOAD_CAMPAIGN", &StorySession::reward_load_campaign},
        {"TUTORIAL_PLAYER", &StorySession::reward_tutorial_player},
        {"FINISHED_TUTORIAL", &StorySession::reward_finished_tutorial},
        {"DISABLE_EVENT", &StorySession::reward_disable_event},
        {"ENABLE_EVENT", &StorySession::reward_disable_event},
        {"SKIRMISH_RULES", &StorySession::reward_skirmish_rules},
        {"RESET_GALACTIC_FILTERS", &StorySession::reward_reset_galactic_filters},
        {"SET_SANDBOX_OBJECTIVES", &StorySession::reward_set_sandbox_objectives},
        {"ENABLE_INVASION", &StorySession::reward_enable_invasion},
        {"RESTRICT_SABOTAGE", &StorySession::reward_restrict_sabotage},
        {"RESTRICT_CORRUPTION", &StorySession::reward_restrict_corruption},
        {"ENABLE_FLEET_COMBINE", &StorySession::reward_enable_fleet_combine},
        {"ENABLE_BOUNTY_COLLECTION", &StorySession::reward_enable_bounty_collection},
        {"DISABLE_BOUNTY_COLLECTION", &StorySession::reward_enable_bounty_collection},
        {"ENABLE_CAMPAIGN_VICTORY_MOVIE", &StorySession::reward_enable_campaign_victory_movie},
        {"ENABLE_SABOTAGE", &StorySession::reward_enable_sabotage},
        {"ENABLE_COMBAT_CINEMATIC", &StorySession::reward_enable_combat_cinematic},
        {"RESTRICT_BLACK_MARKET", &StorySession::reward_restrict_black_market},
        {"RESTRICT_ALL_ABILITIES", &StorySession::reward_restrict_all_abilities},
        {"DISABLE_REINFORCEMENTS", &StorySession::reward_disable_reinforcements},
        {"DISABLE_RETREAT", &StorySession::reward_disable_retreat},
        {"CHANGE_OWNER", &StorySession::reward_change_owner},
        {"DESTROY_OBJECT", &StorySession::reward_change_owner},
        {"BOMBARD_DELAY", &StorySession::reward_change_owner},
    };
    return kHandlers;
}

int32_t StorySession::set_player(const Set& s) const { return s.player; }
bool StorySession::tactical_set(const Set& s) const { return tactical_ && tactical_->set.get() == &s; }

bool StorySession::has_reward_handler(std::string_view name) {
    for (const RewardHandler& h : reward_handlers())
        if (h.name == name) return true;
    return false;
}

std::vector<std::string_view> StorySession::reward_names() {
    std::vector<std::string_view> out;
    for (const RewardHandler& h : reward_handlers()) out.push_back(h.name);
    return out;
}

void StorySession::apply_reward(Set& s, const std::string& type, const std::vector<std::string>& params) {
    {  // the dispatcher's second argument (STATISTIC_CHANGE): the planet of the notification firing this event
        const lua::StoryNotification* fn = s.model.firing_notification();
        reward_firing_planet_ = fn ? fn->planet : std::string();
    }
    for (const RewardHandler& h : reward_handlers())
        if (h.name == type) {
            (this->*h.fn)(s, type, params);
            return;
        }
    if (const StoryRewardRow* row = find_story_reward(type); row && row->owner == StoryRewardOwner::Session) {
        note("reward " + type + " has no handler");  // the coverage table says the session owns it: a table / handler mismatch
    } else if (row && row->owner == StoryRewardOwner::Missing) {
        note("reward " + type + " not implemented (story ledger: missing)");  // retail acts, the port skips it
    } else if (!row) {
        // a Reward_Type the coverage table does not know (a mod's, or a typo) is logged instead of falling off
        // silently; nothing is applied [port: retail's dispatcher ignores an unknown type, 0x456970 default case [M]].
        note("reward " + type + " unknown (no row in the story reward table)");
    }
}

// SET_TECH_LEVEL
void StorySession::reward_set_tech_level(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const int32_t player = sim_->player_of_faction(at(0));
    // REMAINING_GAPS 1.4 (0x461fc0): raises the max first when needed, then Set_Tech_Level with the sweep.
    const int32_t level = to_int(at(1), 1);
    if (player >= 0 && sim_->max_tech_level(player) < level) sim_->set_max_tech_level(player, level);
    if (player >= 0) sim_->set_tech_level(player, level, true);
}

// CREDITS
void StorySession::reward_credits(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    if (s.player >= 0) sim_->add_credits(s.player, static_cast<float>(to_int(at(0), 0)), true);  // 0x456970: notify on (A2K_T10 Q3)
}

// LINK_TACTICAL: wave 2a: recorded for the battle host / begin_battle (not applied here)
void StorySession::reward_link_tactical(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    StoryLinkedTactical l;
    l.frame = frame_;
    l.plot_set = static_cast<int32_t>(s.number);
    l.params = params;
    linked_.push_back(std::move(l));
}

// ENABLE_FOW: fog follow-up (legacy docs/re/FOG_OF_WAR.md §6.6): no Param1 -> FOW off; atoi(P1) 0 -> off + hidden
void StorySession::reward_enable_fow(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const std::string p1 = std::string(ascii_trim(at(0)));
    if (enable_fow_) enable_fow_(!p1.empty(), static_cast<int32_t>(std::atoi(p1.c_str())));
}

// SWITCH_CONTROL: q6 (legacy docs/re/AI_GALACTIC.md §1.2, reward case 0x30): the host's AI (header)
void StorySession::reward_switch_control(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    StorySwitchControl sw;
    sw.frame = frame_;
    sw.plot_set = s.number;
    sw.player_text = std::string(ascii_trim(at(0)));
    sw.ai_type = std::string(ascii_trim(at(1)));
    if (sw.player_text.rfind("#player:", 0) == 0) {
        const int32_t p = to_int(sw.player_text.substr(8), -1);
        sw.player = p >= 0 && static_cast<size_t>(p) < sim_->players().size() ? p : -1;
    } else {
        sw.player = sim_->player_of_faction(sw.player_text);
    }
    if (switch_control_) switch_control_(sw);
}

// ENABLE_VICTORY / VICTORY: story t06 wiring: tactical plot set -> the battle
void StorySession::reward_enable_victory(Set& s, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const bool tactical = tactical_ && tactical_->set.get() == &s;
    const std::string p1 = std::string(ascii_trim(at(0))), p2 = std::string(ascii_trim(at(1)));
    if (tactical && type == "ENABLE_VICTORY" && enable_victory_)
        enable_victory_(!p1.empty(), static_cast<int32_t>(std::atoi(p1.c_str())));
    else if (tactical && type == "VICTORY" && victory_)
        victory_(p1, std::atoi(p2.c_str()) != 0);
    else if (!tactical && type == "ENABLE_VICTORY" && !p1.empty()) {  // the galactic monitor
        if (std::atoi(p1.c_str()) == 0) sim_->victory_hold_raise();
        else sim_->victory_hold_release();
    } else if (!tactical && type == "VICTORY") {  // campaign end (0x462b70 on the galactic monitor)
        const int32_t player = sim_->player_of_faction(p1);
        if (player < 0) lua_messages_.push_back(std::to_string(frame_) + " story: Unable to find faction " + p1 + " to force victory");
        else sim_->story_victory(player, std::atoi(p2.c_str()) != 0);
    }
}

// SET_TACTICAL_MAP
void StorySession::reward_set_tactical_map(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // S4 (legacy docs/re/L1_S4_REMAINING.md §4.4, 0x461d90): Reward_Param1 = map file; Reward_Param2 location via the CRC keyword map
    // (SPACE 1 -> space slot; 0 / missing -> land slot; anything else: "invalid location (GROUND/SPACE)", ignored);
    // Reward_Param3 = a faction name kept with the slot (forced faction [M], not applied by the port).
    const std::string loc_text = at(1);
    const std::string_view loc = ascii_trim(loc_text);
    const std::string map = std::string(ascii_trim(at(0)));
    if (loc.empty() || loc == "0" || ascii_iequals(loc, "GROUND") || ascii_iequals(loc, "LAND")) tactical_map_[0] = map;
    else if (ascii_iequals(loc, "SPACE") || loc == "1") tactical_map_[1] = map;
    else lua_messages_.push_back(std::to_string(frame_) + " story: SET_TACTICAL_MAP failed due to invalid location (GROUND/SPACE): '" +
                                 std::string(loc) + "' (" + std::to_string(params.size()) + " params)");
}

// --- P4 lua (P4_SIM_SYSTEMS 1.4 / 2.4) ---
// GIVE_BLACK_MARKET: 0x7E: the item whose Name equals Param1 (exact), to the plot's player, free
void StorySession::reward_give_black_market(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const std::string item = at(0);
    if (s.player >= 0) sim_->bm_give_item(s.player, ascii_trim(item));
}

// SABOTAGE_STRUCTURE
void StorySession::reward_sabotage_structure(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // 0x81: Param1 planet, Param2 structure type: the first structure of that type there is destroyed (no cost, no
    // saboteur; GALACTIC_SABOTAGE to every plot set, counter + 1). L1P4_LUA_GAPS 3: both params required; Param1 is a
    // game object type name (case-insensitive), the planet is the first planet row of that type (no map-name match);
    // Param2 the structure type, ground special structures only (GalacticSim::sabotage_structure_reward).
    const std::string p1 = std::string(ascii_trim(at(0))), p2 = std::string(ascii_trim(at(1)));
    if (p1.empty() || p2.empty()) {
        lua_messages_.push_back(std::to_string(frame_) +
                                " story: SABOTAGE_STRUCTURE takes two parameters, a planet name and building type");
    } else {
        PlanetIndex row = kInvalidPlanet;
        for (PlanetIndex i = 0; i < sim_->planets().size() && row == kInvalidPlanet; ++i)
            if (ascii_iequals(planet_type_name(i), p1)) row = i;
        const uint32_t type_index = sim_->rules().find_type(p2);
        if (row == kInvalidPlanet)
            lua_messages_.push_back(std::to_string(frame_) + " story: SABOTAGE_STRUCTURE failed due to invalid planet " + p1);
        else if (type_index == galactic::kNoIndex || !sim_->sabotage_structure_reward(row, type_index))
            lua_messages_.push_back(std::to_string(frame_) + " story: SABOTAGE_STRUCTURE failed due to non-existent structure " + p2);
    }
}

// --- end P4 lua ---
// --- a1h t04 (A1_READINGS §31.6) ---
// INVADE_PLANET
void StorySession::reward_invade_planet(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const std::string p1 = std::string(ascii_trim(at(0))), p2 = std::string(ascii_trim(at(1)));
    PlanetIndex row = kInvalidPlanet;
    for (PlanetIndex i = 0; !p1.empty() && i < sim_->planets().size() && row == kInvalidPlanet; ++i)
        if (ascii_iequals(planet_type_name(i), p1)) row = i;
    if (!p1.empty() && row == kInvalidPlanet)  // [port] the original logs and then crashes on the null planet
        lua_messages_.push_back(std::to_string(frame_) + " story: INVADE_PLANET unable to find planet " + p1);
    else if (row != kInvalidPlanet)
        invade_planet_reward(s.player, row, p2);
}

// --- OI lua (P4_SIM_SYSTEMS 3.3 / 6.4) ---
// LOCK_UNIT
void StorySession::reward_lock_unit(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // 0x4D: Param1 = unit type name (shipped data), locked for the plot's player in the same list as the super-weapon
    // hack and Lua Lock_Tech (GalacticSim::lock_type). Unknown type: logged, ignored [port message].
    const std::string p1 = at(0);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    if (s.player >= 0 && type_index != galactic::kNoIndex) sim_->lock_type(s.player, type_index, true);
    else if (type_index == galactic::kNoIndex)
        lua_messages_.push_back(std::to_string(frame_) + " story: LOCK_UNIT failed due to unknown unit type '" + p1 + "'");
}

// BUILDABLE_UNIT
void StorySession::reward_buildable_unit(Set& s, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // REMAINING_GAPS 1.5 item 2 (reward 1, 0x45e8b0): Param1 leaves the locked list and joins the unlocked list,
    // Param2 (the type it supersedes, e.g. Z95 -> X-Wing) joins the locked list; then the Good_Side_Name faction
    // raises its tech when no sliceable candidate remains (GalacticSim::buildable_unit_reward).
    const std::string p1 = at(0), p2 = at(1);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    const uint32_t obsolete = ascii_trim(p2).empty() ? galactic::kNoIndex : sim_->rules().find_type(ascii_trim(p2));
    if (s.player >= 0 && type_index != galactic::kNoIndex) sim_->buildable_unit_reward(s.player, type_index, obsolete);
    else if (type_index == galactic::kNoIndex)
        lua_messages_.push_back(std::to_string(frame_) + " story: " + type + " failed due to unknown unit type '" + p1 + "'");
}

// ENABLE_BUILDABLE
void StorySession::reward_enable_buildable(Set& s, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // REMAINING_GAPS 1.5 (reward 0x70): Param1 leaves the plot player's production-disabled list (GUI build bar and
    // AI production only; not buildability, not an unlock).
    const std::string p1 = at(0);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    if (s.player >= 0 && type_index != galactic::kNoIndex) sim_->set_production_disabled(s.player, type_index, false);
    else if (type_index == galactic::kNoIndex)
        lua_messages_.push_back(std::to_string(frame_) + " story: " + type + " failed due to unknown unit type '" + p1 + "'");
}

// REMOVE_CORRUPTION
void StorySession::reward_remove_corruption(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // Param1 planet (map name, else planet type name [port]): a corrupted planet starts the
    // timed removal (wrapper 0x3f6770, GRC 4.3) over Param2 seconds (default 10.0; the sim's guard refuses an
    // uncorrupted planet or a running transition). No shipped event uses it.
    const std::string p1 = at(0);
    const std::string_view pn = ascii_trim(p1);
    const auto& names = sim_->map().planets.name;
    PlanetIndex row = kInvalidPlanet;
    for (PlanetIndex i = 0; i < sim_->planets().size() && row == kInvalidPlanet; ++i)
        if ((i < names.size() && ascii_iequals(names[i], pn)) || ascii_iequals(planet_type_name(i), pn)) row = i;
    if (row == kInvalidPlanet)
        lua_messages_.push_back(std::to_string(frame_) + " story: REMOVE_CORRUPTION failed due to unknown planet '" + p1 + "'");
    else {
        const std::string p2 = std::string(ascii_trim(at(1)));
        const float seconds = p2.empty() ? 10.0f : std::strtof(p2.c_str(), nullptr);
        sim_->begin_corruption_removal(row, seconds);
    }
}

// --- GRC reveal (legacy docs/re/GALACTIC_REVEAL_CORRUPTION.md §1.5, 0x456970) ---
// REVEAL_PLANET
void StorySession::reward_reveal_planet(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // 0x33: Param1 planet TYPE name, Param2 int; both required (else a no-op): every planet of that type gets the
    // local player's revealed byte := atoi(Param2) != 0.
    const std::string p1 = std::string(ascii_trim(at(0))), p2 = std::string(ascii_trim(at(1)));
    if (!p1.empty() && !p2.empty()) {
        const uint32_t type_index = sim_->rules().find_type(p1);
        if (type_index != galactic::kNoIndex) sim_->reveal_planets_of_type(type_index, to_int(p2, 0) != 0);
        else lua_messages_.push_back(std::to_string(frame_) + " story: REVEAL_PLANET failed due to unknown planet type '" + p1 + "'");
    }
}

// REVEAL_ALL_PLANETS: 0x39
void StorySession::reward_reveal_all_planets(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& /*params*/) {
    sim_->reveal_all_planets();
}

// ENABLE_GALACTIC_REVEAL: 0x44: auto-reveal := atoi(Param1) != 0; missing Param1 -> logged
void StorySession::reward_enable_galactic_reveal(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const std::string p1 = std::string(ascii_trim(at(0)));
    if (p1.empty()) lua_messages_.push_back(std::to_string(frame_) + " story: ENABLE_GALACTIC_REVEAL failed due to missing Param1");
    else sim_->set_planet_auto_reveal(to_int(p1, 0) != 0);
}

// SET_PLANET_VISIBILITY_LEVEL
void StorySession::reward_set_planet_visibility_level(Set& /*s*/, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // 0x51 (GRC 2.3, 0x461a60): Param1 planet (map name, else planet type name [port], as REMOVE_CORRUPTION), Param2
    // faction, Param3 level name or "none" (remove), Param4 entry key, Param5 seconds (missing = -1 = never).
    const std::string p1 = at(0);
    const std::string_view pn = ascii_trim(p1);
    const auto& names = sim_->map().planets.name;
    PlanetIndex row = kInvalidPlanet;
    for (PlanetIndex i = 0; i < sim_->planets().size() && row == kInvalidPlanet; ++i)
        if ((i < names.size() && ascii_iequals(names[i], pn)) || ascii_iequals(planet_type_name(i), pn)) row = i;
    const std::string p2 = std::string(ascii_trim(at(1))), p3 = std::string(ascii_trim(at(2))), p4 = std::string(ascii_trim(at(3))),
                      p5 = std::string(ascii_trim(at(4)));
    const float seconds = p5.empty() ? -1.0f : static_cast<float>(std::atof(p5.c_str()));
    if (row == kInvalidPlanet)
        lua_messages_.push_back(std::to_string(frame_) + " story: " + type + " failed due to unknown planet '" + p1 + "'");
    else
        sim_->story_set_planet_visibility(row, p2, p3, p4, seconds);
}

// --- end GRC reveal ---
// --- end OI lua ---
// --- OI galactic (owner: galactic agent; STRATEGIC_GAPS 1.3 / 4, shipped event data) ---
// DISABLE_BUILDABLE
void StorySession::reward_disable_buildable(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // REMAINING_GAPS 1.5 (reward 0x6F): Param1 joins the plot player's production-disabled list (GUI build bar and
    // AI production only; buildability ignores it). ENABLE_BUILDABLE removes it.
    const std::string p1 = at(0);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    if (s.player >= 0 && type_index != galactic::kNoIndex) sim_->set_production_disabled(s.player, type_index, true);
    else if (type_index == galactic::kNoIndex)
        lua_messages_.push_back(std::to_string(frame_) + " story: DISABLE_BUILDABLE failed due to unknown unit type '" + p1 + "'");
}

// UNIQUE_UNIT / SPAWN_HERO
void StorySession::reward_unique_unit(Set& s, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // GALAXY_MAP_PRESENTATION §7.1 (handler 0x4626a0, shared by both rewards): Param1 type, Param2 planet (map name, else
    // planet type name [port]), Param3 copy count (atoi; empty -> 1; < 1 -> none). Anchor = that planet; missing from
    // the map -> the lowest-index planet the plot player owns ([M] the per-owner list order; §7.2: Corellia in Heart of
    // the Maw); none -> fails (logged). Not owned by the player -> the nearest owned planet (squared distance from the
    // anchor, strict <, row order); then an enemy fleet in its orbit (GalacticSim::blockaded) -> the nearest owned
    // planet without one, none -> keep. [port] "fully owned" = PlanetState::owner (the port keeps one owner field).
    // Each copy goes through GalacticSim::spawn_unit (the planet create path 0x400b40; companies as transports).
    const std::string p1 = at(0), p2 = at(1), p3 = at(2);
    const std::string_view pn = ascii_trim(p2);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    const auto& names = sim_->map().planets.name;
    const auto& planets = sim_->planets();
    PlanetIndex row = kInvalidPlanet;
    if (!pn.empty())
        for (PlanetIndex i = 0; i < planets.size() && row == kInvalidPlanet; ++i)
            if ((i < names.size() && ascii_iequals(names[i], pn)) || ascii_iequals(planet_type_name(i), pn)) row = i;
    const int32_t pl = s.player;
    auto owned = [&](PlanetIndex i) { return planets[i].is_planet && !planets[i].destroyed && planets[i].owner == pl; };
    if (row == kInvalidPlanet && pl >= 0)
        for (PlanetIndex i = 0; i < planets.size() && row == kInvalidPlanet; ++i)
            if (owned(i)) row = i;
    auto nearest = [&](PlanetIndex from, bool unblocked) {
        PlanetIndex best = kInvalidPlanet;
        float best_d = 0.0f;
        for (PlanetIndex i = 0; i < planets.size(); ++i) {
            if (!owned(i) || (unblocked && sim_->blockaded(i, pl))) continue;
            const float dx = planets[i].position.x - planets[from].position.x, dy = planets[i].position.y - planets[from].position.y,
                        dz = planets[i].position.z - planets[from].position.z;
            const float d = dx * dx + dy * dy + dz * dz;
            if (best == kInvalidPlanet || d < best_d) {
                best = i;
                best_d = d;
            }
        }
        return best;
    };
    if (row != kInvalidPlanet && pl >= 0 && !owned(row))
        if (const PlanetIndex n = nearest(row, false); n != kInvalidPlanet) row = n;
    if (row != kInvalidPlanet && pl >= 0 && sim_->blockaded(row, pl))
        if (const PlanetIndex n = nearest(row, true); n != kInvalidPlanet) row = n;
    const int32_t copies = ascii_trim(p3).empty() ? 1 : to_int(p3, 1);
    if (pl >= 0 && type_index != galactic::kNoIndex && row != kInvalidPlanet) {
        // Each created copy raises CONSTRUCT inside the creation call (spawn hook), as 0x400b40 does (A2I_T01 §3.3,
        // legacy docs/re/A2K_T07_STORY_LOAD_RE.md §4): at load and at T9 alike.
        for (int32_t k = 0; k < copies; ++k) sim_->spawn_unit(pl, row, type_index);
    } else if (!ascii_trim(p1).empty()) {
        lua_messages_.push_back(std::to_string(frame_) + " story: " + type + " failed for '" + p1 + "' at '" + p2 + "'");
    }
}

// SET_MAX_TECH_LEVEL
void StorySession::reward_set_max_tech_level(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // Param1 faction, Param2 level (shipped: Rebel acts I-IV, 1..4): the player's max tech (P +0x88), which
    // buildability step 7 compares with Build_Advances_Tech_Level [inferred from SET_TECH_LEVEL's params].
    const int32_t player = sim_->player_of_faction(at(0));
    if (player >= 0) sim_->set_max_tech_level(player, to_int(at(1), 5));
}

// DISABLE_AUTORESOLVE / ENABLE_AUTORESOLVE
void StorySession::reward_disable_autoresolve(Set& /*s*/, const std::string& type, const std::vector<std::string>& /*params*/) {
    autoresolve_disabled_ = type == "DISABLE_AUTORESOLVE";  // BT §1.6 story lock, global flag [M]
}

// RESTRICT_AUTORESOLVE
void StorySession::reward_restrict_autoresolve(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // Param1 planet (map name, else planet type name [port]), Param2 1 = add to the lock list, 0 = remove [M].
    const std::string p1 = at(0);
    const std::string_view pn = ascii_trim(p1);
    const auto& names = sim_->map().planets.name;
    PlanetIndex row = kInvalidPlanet;
    for (PlanetIndex i = 0; i < sim_->planets().size() && row == kInvalidPlanet; ++i)
        if ((i < names.size() && ascii_iequals(names[i], pn)) || ascii_iequals(planet_type_name(i), pn)) row = i;
    if (row != kInvalidPlanet) {
        const auto it = std::find(autoresolve_planets_.begin(), autoresolve_planets_.end(), row);
        if (to_int(at(1), 1) != 0) {
            if (it == autoresolve_planets_.end()) autoresolve_planets_.push_back(row);
        } else if (it != autoresolve_planets_.end()) {
            autoresolve_planets_.erase(it);
        }
    } else {
        lua_messages_.push_back(std::to_string(frame_) + " story: RESTRICT_AUTORESOLVE failed due to unknown planet '" + p1 + "'");
    }
}

// --- end OI galactic ---
// TRIGGER_AI
void StorySession::reward_trigger_ai(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    // STY1 §5.x: P1 flag, P2 faction (both required, silent otherwise), P3 optional planet type. Sets the AI flag that
    // Check_Story_Flag reads (the port keeps AI flags on the plot models: raised on every set's model [port]).
    const std::string flag = params.size() > 0 ? std::string(ascii_trim(params[0])) : std::string();
    const std::string faction = params.size() > 1 ? std::string(ascii_trim(params[1])) : std::string();
    if (!flag.empty() && !faction.empty()) {
        const int32_t player = sim_->player_of_faction(faction);
        if (player < 0) {
            note("TRIGGER_AI failed: unknown faction " + faction);
        } else {
            int32_t loc = -1;  // "no target", the value Check_Story_Flag looks up for a nil location
            if (params.size() > 2 && !ascii_trim(params[2]).empty()) {
                const PlanetIndex row = reward_planet(std::string(ascii_trim(params[2])));
                if (row == kInvalidPlanet) note("TRIGGER_AI: Unable to find planet " + std::string(ascii_trim(params[2])));
                else loc = static_cast<int32_t>(sim_->store().id(sim_->planets()[row].object));
            }
            for (auto& set : sets_) set->model.raise_ai_flag(player, flag, loc);
        }
    }
}

// PICK_PLANET
void StorySession::reward_pick_planet(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    pick_planet(params);  // mcx6 (STORY_REWARDS_GALACTIC §1.16)
}

// RANDOM_STORY
void StorySession::reward_random_story(Set& s, const std::string& /*type*/, const std::vector<std::string>& /*params*/) {
    random_story(s);  // mcx6 (§1.15)
}

// --- mcx6: PICK_PLANET and RANDOM_STORY (legacy docs/re/STORY_REWARDS_GALACTIC.md §1.15, §1.16) ---
namespace {
constexpr uint32_t kRandomStorySalt = 0x52414e44u;  // "RAND": the RANDOM_STORY stream's seed = synced state ^ this
}  // namespace
void StorySession::pick_planet(const std::vector<std::string>& params) {
    // P1 FILTER name (exact; unknown = FILTER_NONE), P2 placeholder; both required (silent). The first planet in row order
    // that passes the filter against the LOCAL player [port: row order stands in for the mode's planet object order].
    const std::string p1 = params.size() > 0 ? std::string(ascii_trim(params[0])) : std::string();
    const std::string p2 = params.size() > 1 ? std::string(ascii_trim(params[1])) : std::string();
    if (p1.empty() || p2.empty()) return;
    static constexpr std::string_view kFilters[] = {"FILTER_NONE",          "FILTER_FRIENDLY_ONLY",    "FILTER_NEUTRAL_ONLY",
                                                    "FILTER_ENEMY_ONLY",    "FILTER_FRIENDLY_AND_NEUTRAL",
                                                    "FILTER_ENEMY_AND_NEUTRAL", "FILTER_FRIENDLY_AND_ENEMY"};
    int32_t filter = 0;
    for (size_t i = 0; i < std::size(kFilters); ++i)
        if (p1 == kFilters[i]) filter = static_cast<int32_t>(i);
    const int32_t local = sim_->local_player();
    PlanetIndex pick = kInvalidPlanet;
    for (PlanetIndex i = 0; i < sim_->planets().size() && pick == kInvalidPlanet; ++i) {
        const galactic::PlanetState& p = sim_->planets()[i];
        if (!p.is_planet) continue;
        const bool friendly = sim_->allied(local, p.owner);              // 0x39a230
        const bool enemy = local >= 0 && sim_->relation(local, p.owner) == galactic::Relation::Enemy;  // 0x39a450
        bool pass = true;
        switch (filter) {
        case 1: pass = friendly; break;
        case 2: pass = !friendly && !enemy; break;
        case 3: pass = enemy; break;
        case 4: pass = !enemy; break;
        case 5: pass = !friendly; break;
        case 6: pass = friendly || enemy; break;
        default: break;
        }
        if (pass) pick = i;
    }
    if (pick == kInvalidPlanet) return;  // no planet passes: nothing, no log
    DefinitionEdit e;
    e.kind = 1;
    e.a = ascii_upper(p2);
    e.b = planet_type_name(pick);
    note("Replacing all instances of " + e.a + " with planet " + e.b);
    // The current mode's story manager: the attached battle's tactical plot set, else every galactic plot set. Each
    // replacement logs its "EVENT ..." line (0x45db20 / the list overrides).
    if (tactical_ && tactical_->set) {
        e.tactical = true;
        e.set = tactical_->set->number;
    }
    std::vector<std::string> lines;
    add_definition_edit(std::move(e), &lines);
    for (const std::string& l : lines) note(l);
}

void StorySession::add_definition_edit(DefinitionEdit e, std::vector<std::string>* log) {
    std::vector<EditChange> undo;
    if (!apply_definition_edit(e, &undo, log)) return;
    if (e.tactical) ++tactical_applied_;
    def_edits_.push_back(std::move(e));
    def_undo_.push_back(std::move(undo));
}

bool StorySession::apply_definition_edit(const DefinitionEdit& e, std::vector<EditChange>* undo, std::vector<std::string>* log) {
    Set* tac = tactical_ && tactical_->set && tactical_->set->number == e.set ? tactical_->set.get() : nullptr;
    if (e.tactical && !tac) return false;
    if (e.kind == 1) {
        auto replace = [&](lua::StoryModel& m, uint32_t model) {
            std::vector<lua::StoryModel::ParamChange> changes;
            m.replace_placeholder(e.a, e.b, log, &changes);
            if (undo)
                for (lua::StoryModel::ParamChange& c : changes)
                    undo->push_back({model, c.plot, c.event, c.index, c.reward, std::move(c.before)});
        };
        if (e.tactical) {
            replace(tac->model, kTacticalModel);
        } else {
            for (size_t i = 0; i < sets_.size(); ++i) replace(sets_[i]->model, static_cast<uint32_t>(i));
        }
        return true;
    }
    if (e.kind != 0) return false;
    Set* target = e.tactical ? tac : nullptr;
    if (!e.tactical)
        for (const auto& sp : sets_)
            if (sp->number == e.set) target = sp.get();
    if (!target) return false;
    std::string err;
    if (target->model.add_plot(e.a, e.b, true, {}, &err) == UINT32_MAX) {
        note("RANDOM_STORY: " + err);
        return false;
    }
    if (!e.tactical) {
        std::vector<lua::StoryModel*> models;  // the new plot joins the galactic plot table
        for (const auto& sp : sets_) models.push_back(&sp->model);
        lua_->table.assign(std::move(models));
    }
    return true;
}

void StorySession::undo_definition_edit(const DefinitionEdit& e, const std::vector<EditChange>& undo) {
    Set* tac = tactical_ && tactical_->set ? tactical_->set.get() : nullptr;
    if (e.kind == 1) {
        for (auto it = undo.rbegin(); it != undo.rend(); ++it) {
            lua::StoryModel* m = nullptr;
            if (it->model == kTacticalModel) m = tac ? &tac->model : nullptr;
            else if (it->model < sets_.size()) m = &sets_[it->model]->model;
            if (m) m->undo_changes({lua::StoryModel::ParamChange{it->plot, it->event, it->reward, it->index, it->before}});
        }
        return;
    }
    if (e.kind != 0) return;
    if (e.tactical) {
        if (tac) tac->model.remove_last_plot();
        return;
    }
    for (const auto& sp : sets_)
        if (sp->number == e.set) sp->model.remove_last_plot();
    std::vector<lua::StoryModel*> models;
    for (const auto& sp : sets_) models.push_back(&sp->model);
    lua_->table.assign(std::move(models));
}

void StorySession::drop_tactical_edits() {
    for (size_t i = def_edits_.size(); i-- > 0;)
        if (def_edits_[i].tactical) {
            def_edits_.erase(def_edits_.begin() + static_cast<std::ptrdiff_t>(i));
            def_undo_.erase(def_undo_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    tactical_applied_ = 0;
}

void StorySession::random_story(Set& s) {
    // §1.15: pools from the current galaxy (the local player's view), plot Random_Plot_<k>, every draw on the free RNG.
    const galactic::GalacticSim& g = *sim_;
    const galactic::GalacticRules& rules = g.rules();
    const int32_t local = g.local_player();
    RandomStoryInput in;
    in.local_player = local;
    in.triggers = rules.constants.random_story_triggers;
    in.rewards = rules.constants.random_story_rewards;
    in.max_triggers = rules.constants.random_story_max_triggers;
    // The side's lists: [0] Rebel for the Good_Side_Name faction, else [1] Empire [M].
    size_t side = 1;
    if (local >= 0 && static_cast<size_t>(local) < g.players().size()) {
        const uint32_t f = g.players()[static_cast<size_t>(local)].faction;
        if (f < rules.factions.size() && ascii_iequals(rules.factions[f].name, rules.constants.good_side_name)) side = 0;
        in.local_credits = g.players()[static_cast<size_t>(local)].account.credits;
    }
    in.construction = rules.constants.random_story_construction[side];
    in.destroy = rules.constants.random_story_destroy[side];
    in.buildable = rules.constants.random_story_buildable[side];
    in.unit = rules.constants.random_story_unit[side];
    for (PlanetIndex i = 0; i < g.planets().size(); ++i) {
        const galactic::PlanetState& p = g.planets()[i];
        if (!p.is_planet || p.destroyed) continue;
        RandomStoryInput::Planet rp;
        rp.name = planet_type_name(i);
        rp.owner = p.owner;
        rp.ground_level = g.ground_base_level(i);
        const int32_t slots = p.type < rules.types.size() ? rules.types[p.type].ground_structure_slots : -1;  // 0x372400 [M]
        rp.ground_max = std::min(5, slots >= 0 ? slots : 5);
        rp.space_level = p.starbase_level;
        rp.space_max = g.max_starbase_level(i);
        if (local >= 0 && p.owner == local) in.own_planets.push_back(std::move(rp));
        else if (g.planet_revealed_raw(i)) in.other_planets.push_back(std::move(rp));
    }
    for (const objects::ObjectHandle h : g.store().all_objects()) {  // named heroes, object order
        if (!g.store().alive(h)) continue;
        const auto t = static_cast<uint32_t>(g.store().type(h));
        if (t >= rules.types.size() || !rules.types[t].named_hero) continue;
        if (g.store().owner(h) == local) in.own_heroes.push_back(rules.types[t].name);
        else in.enemy_heroes.push_back(rules.types[t].name);
    }
    const uint32_t k = ++random_story_count_;
    // [port] The session's own RANDOM_STORY stream (retail: the free RNG), seeded at the first one from the synced state.
    if (k == 1) random_story_rng_.seed(rng_->synced().state() ^ kRandomStorySalt);
    const RandomStoryPlot plot = build_random_story(k, in, random_story_rng_);
    for (const std::string& line : plot.log) note(line);
    // Plot player := the local player: the plot joins that player's set (the current mode's story manager); a running
    // battle's tactical set takes it while a battle is attached (a tactical edit: replayed when a load rebuilds the battle).
    DefinitionEdit e;
    e.kind = 0;
    e.a = plot.name;
    e.b = plot.xml;
    if (tactical_ && tactical_->set) {
        e.tactical = true;
        e.set = tactical_->set->number;
    } else {
        Set* target = &s;
        for (const auto& sp : sets_)
            if (sp->player == local) {
                target = sp.get();
                break;
            }
        e.set = target->number;
    }
    add_definition_edit(std::move(e));
}
// --- end mcx6 ---

// --- OI galactic (owner: galactic agent): story lock 0x4472a0 ---
bool StorySession::autoresolve_locked(PlanetIndex planet) const {
    return autoresolve_disabled_ ||
           std::find(autoresolve_planets_.begin(), autoresolve_planets_.end(), planet) != autoresolve_planets_.end();
}
// --- end OI galactic ---

// --- mcx6 t03 (legacy docs/re/STORY.md §5 "Battle composition" / "Enter family match") ---
void StorySession::record_battle_composition(PlanetIndex planet) {
    comp_local_.clear();
    comp_other_.clear();
    if (planet >= sim_->planets().size()) return;
    const int32_t local = sim_->local_player();
    const objects::ObjectStore& st = sim_->store();
    for (const uint32_t f : sim_->planets()[planet].orbit) {
        if (f >= sim_->fleets().size() || !sim_->fleets()[f].alive) continue;
        const galactic::FleetState& fl = sim_->fleets()[f];
        std::vector<int32_t>& side = fl.owner == local ? comp_local_ : comp_other_;
        for (const objects::ObjectHandle h : fl.contents) {
            if (!st.exists(h)) continue;
            const objects::TypeIndex t = st.type(h);
            side.push_back(t < types_->raw().type_count() ? types_->get(t, objects::tags::Ship_Class) : -1);
        }
    }
}

void StorySession::enter_fleet(lua::StoryNotification& n, const std::vector<uint32_t>& fleets, int32_t owner) const {
    std::vector<objects::ObjectHandle> contents;
    for (const uint32_t f : fleets)
        for (const objects::ObjectHandle h : sim_->fleets()[f].contents) contents.push_back(h);
    n.fleet_direct = static_cast<int32_t>(contents.size());
    // 0x3a9760 on the fleet: it has contents and every one of them is hidden (galactic stealth).
    n.fleet_hidden = !contents.empty() && std::all_of(contents.begin(), contents.end(), [this](objects::ObjectHandle h) {
        return sim_->hidden(h);
    });
    n.fleet_raid = raid_test_ && !contents.empty() && raid_test_(owner, contents);
}

void StorySession::orbit_names(PlanetIndex planet, std::vector<std::string>& out) const {
    if (planet >= sim_->planets().size()) return;
    for (const uint32_t f : sim_->planets()[planet].orbit)
        if (f < sim_->fleets().size() && sim_->fleets()[f].alive)
            for (const objects::ObjectHandle h : sim_->fleets()[f].contents) add_unit_names(h, out);
}
// --- end mcx6 t03 ---

// --- S4 (owner: S4 agent): STORY_LOAD_TACTICAL_MAP / SET_TACTICAL_MAP (legacy docs/re/L1_S4_REMAINING.md §4.4) ---
void StorySession::load_tactical_map(PlanetIndex planet, bool space, uint64_t frame) {
    frame_ = frame;
    StoryTrigger t;
    t.frame = frame;
    t.index = static_cast<uint32_t>(triggers_.size());
    t.kind = "LoadTacticalMap";
    t.event.kind = galactic::GalacticEventKind::Count;
    t.event.planet = planet;
    t.event.value = space ? 1 : 0;
    const auto& names = sim_->map().planets.name;
    if (planet < names.size()) t.planet = names[planet];
    lines_.push_back(t.text());
    triggers_.push_back(t);
    lua::StoryNotification n;
    n.planet = planet_type_name(planet);
    n.value = space ? 1.0 : 0.0;
    const std::string via = "trigger:LoadTacticalMap#" + std::to_string(t.index);
    for (size_t si = 0; si < sets_.size(); ++si) {  // the current (galactic) story, all plots, synchronously
        Set& s = *sets_[si];
        s.model.load_map_hero = [this, planet](std::string_view type, size_t index) {
            // Param2 hero entry i: the i-th object of that type in the galactic store (newest first [port]), its first
            // container ancestor that is a planet must be the battle planet.
            const objects::TypeIndex ti = types_->resolve_name(type);
            if (ti == objects::kNone) return false;
            const std::vector<objects::ObjectHandle> all = store_->find_all_of_type(ti);
            if (index >= all.size()) return false;
            objects::ObjectHandle h = all[index];
            for (int depth = 0; depth < 8 && h; ++depth) {
                const objects::ObjectHandle c = sim_->container_of(h);
                if (!c) break;
                for (PlanetIndex p = 0; p < sim_->planets().size(); ++p)
                    if (sim_->planets()[p].object == c) return p == planet;
                h = c;
            }
            return false;
        };
        s.model.dispatch("STORY_LOAD_TACTICAL_MAP", n);
        s.model.load_map_hero = {};
        collect(si, via);
    }
}

std::string StorySession::take_tactical_map(bool space) { return std::exchange(tactical_map_[space ? 1 : 0], std::string()); }
// --- end S4 ---

void StorySession::collect(size_t set, std::string_view via) { collect_set(*sets_[set], static_cast<uint32_t>(set), via); }

void StorySession::collect_set(Set& s, uint32_t number, std::string_view via) {
    collect_one(s, number, via);
    // a galactic set's Lua Story_Event / TRIGGER_EVENT / STORY_ELEMENT reaches the other galactic sets' plots
    // (one plot table, legacy docs/re/STORY.md §2.4): their fires are logged with the same cause, after this set's, in set order.
    if (number < sets_.size() && sets_[number].get() == &s)
        for (size_t i = 0; i < sets_.size(); ++i)
            if (i != number) collect_one(*sets_[i], static_cast<uint32_t>(i), via);
}

void StorySession::collect_one(Set& s, uint32_t number, std::string_view via) {
    const auto& fired = s.model.fired();
    for (; s.fired_seen < fired.size(); ++s.fired_seen) {
        const lua::StoryFired& f = fired[s.fired_seen];
        StoryLogEntry e;
        e.frame = frame_;
        e.sequence = f.sequence;
        e.plot_set = number;
        e.plot = f.plot_name;
        e.event = f.event_name;
        e.type = f.event_type;
        e.params = join_params(s.model.plot(f.plot).events[f.event].event_params);
        e.reward = f.reward_type.empty() ? std::string("-") : f.reward_type + join_params(f.reward_params);
        e.via = std::string(via);
        lines_.push_back(e.text());
        log_.push_back(std::move(e));
    }
    auto& errs = s.model.script_errors();
    for (const std::string& m : errs) lua_messages_.push_back(std::to_string(frame_) + " story: " + m);
    errs.clear();
}

// q6 [port reading] (header comment, legacy docs/re/STORY.md §8 item 9): one resume of the new script's threads at load, so a
// PGStoryMode state machine is in its first state's PumpEvents (CurrentState == NextState) before the first story event
// can fire. Not a Service: LastService / the rate gate are untouched, the first T9 still services the script.
void StorySession::start_threads_at_load(Set& s, uint32_t number, Script& sc, double seconds) {
    sc.vm->set_time(seconds);
    sc.vm->set_frame(static_cast<uint32_t>(frame_));
    ++script_runs_;
    sc.vm->service_threads();
    const auto& errors = sc.vm->errors();
    for (; sc.errors_seen < errors.size(); ++sc.errors_seen) lua_note(sc, errors[sc.errors_seen]);
    collect_set(s, number, "load");
}

// One plot script's Lua service (T9 step 3), gated by its ServiceRate / LastService.
void StorySession::service_script(size_t si, Script& sc, uint64_t frame, double seconds) {
    service_script_in(*sets_[si], static_cast<uint32_t>(si), sc, frame, seconds);
}

void StorySession::service_script_in(Set& s, uint32_t si, Script& sc, uint64_t frame, double seconds) {
    std::string err;
    script_runs_ += s.model.deliver_script_triggers(sc.plot, *sc.vm, &err);  // only fires made before the VM existed
    if (!err.empty()) lua_note(sc, err);
    collect_set(s, si, "lua");
    // #51 t05 service gate (0x52f720 [H]): the script's own Lua globals, read on every T9. No numeric ServiceRate: no
    // service (PGStateMachine's Base_Definitions sets 0.2). A service when LastService is not a number (nil from
    // Common_Base_Definitions: the first T9) or now - LastService > ServiceRate (strict, in double); then LastService := now.
    // now = (double)((float)NOW / 30.0f), a float divide of the global logic frame (the host frame, counted from the
    // session start and incremented before T9, not restarted for a battle), so galactic and tactical plots share one
    // clock. The script's own time (Sleep, GetCurrentTime) stays `seconds`, the mode clock.
    lua_State* L = sc.vm->state();
    auto global_number = [L](const char* name, double& out) {
        lua_pushstring(L, name);
        lua_rawget(L, LUA_GLOBALSINDEX);
        const bool is_number = lua_type(L, -1) == LUA_TNUMBER;
        if (is_number) out = lua_tonumber(L, -1);
        lua_pop(L, 1);
        return is_number;
    };
    double rate = 0.0, last = 0.0;
    if (!global_number("ServiceRate", rate)) return;
    const double now = static_cast<double>(static_cast<float>(frame) / 30.0f);
    if (global_number("LastService", last) && !(now - last > rate)) return;
    sc.vm->set_time(seconds);
    sc.vm->set_frame(static_cast<uint32_t>(frame));
    ++script_runs_;
    sc.vm->service_threads();
    if (!sc.vm->exit_requested()) {  // retail releases an exited script instead [port: its threads are already killed]
        lua_pushstring(L, "LastService");
        lua_pushnumber(L, now);
        lua_rawset(L, LUA_GLOBALSINDEX);
    }
    sc.serviced = true;  // saved mirrors of the Lua gate (the story save layout is unchanged); nothing reads them
    sc.last_service = now;
    sc.rate = rate;
    const auto& errors = sc.vm->errors();
    for (; sc.errors_seen < errors.size(); ++sc.errors_seen) lua_note(sc, errors[sc.errors_seen]);
    collect_set(s, si, "lua");
}

// T9 (legacy docs/re/STORY.md §4.1): [the port's stand-in for the synchronous game notifications of this tick:
// the galactic stream and host events, then the player-scoped polls] -> STORY_ELAPSED -> per plot in
// table order: Lua service, then (active plots) inactivity timers, FLAG poll, timeouts ->
// OBJECTIVE_TIMEOUT. UNIT_PROXIMITY, CHECK_DESTROYED, FOG reveals and GENERIC battle_end_closed have
// no source yet. Rewards applied by the host raise new galactic events: routed in further rounds.
double StorySession::t9_seconds(uint64_t mode_frame) {
    return lua::StoryModel::t9_seconds(mode_frame, 1.0f / 30.0f);
}

void StorySession::service(uint64_t frame, double mode_seconds, bool galactic_top) {
    frame_ = frame;
    seconds_ = mode_seconds;
    {  // staggered scheduled Lua collections, before any plot script of this service runs
        std::vector<lua::LuaVm*> vms;  // galactic sets, then the tactical set, scripts in set order (saved orders)
        for (const auto& s : sets_)
            for (const Script& sc : s->scripts) vms.push_back(sc.vm.get());
        if (tactical_ && tactical_->set)
            for (const Script& sc : tactical_->set->scripts) vms.push_back(sc.vm.get());
        lua::collect_scheduled(vms, frame, lua_gc_pf_);
    }
    // the T9 "paused" argument = the galactic pause / battle-pending counter 0x140b1540c > 0 (legacy docs/re/STORY.md 4.1
    // step 2, STRATEGIC_GAPS 4 [H]) - the counter only: the story block (GalacticSim::story_block) freezes the mode frame
    // too but is not this argument. Only galactic story time is ever paused (the tactical T9 passes false).
    const bool paused = sim_->pause_count() > 0;
    for (const auto& s : sets_) s->model.set_clock(static_cast<uint32_t>(frame), mode_seconds, paused);
    for (int round = 0; round < kMaxRounds; ++round) {
        // Notifications raised since the last service: galactic stream, then host events.
        scratch_.clear();
        sim_->drain_events(scratch_);
        if (drain_tap_ && !scratch_.empty()) drain_tap_(round, scratch_);  // OI host: presentation tap (read-only)
        if (scoring_tap_ && !scratch_.empty()) scoring_tap_(scratch_);      // GameScoring events (copied)
        std::vector<StoryTrigger> batch;
        batch.reserve(scratch_.size() + pending_host_.size() + pending_ui_.size());
        for (const galactic::GalacticEvent& e : scratch_)
            if (story_visible(e)) batch.push_back(translate(e));
        poll_planets(batch);  // wave 1: PLANET_DESTROYED (no stream event)
        for (StoryTrigger& h : pending_host_) batch.push_back(std::move(h));
        pending_host_.clear();
        for (StoryTrigger& u : pending_ui_) batch.push_back(std::move(u));  // wave 1: notify_ui
        pending_ui_.clear();
        if (round > 0 && batch.empty()) break;
        for (StoryTrigger& t : batch) {
            t.frame = frame;
            t.index = static_cast<uint32_t>(triggers_.size());
            lines_.push_back(t.text());
            triggers_.push_back(t);
            route(triggers_.back());
        }
        if (round > 0) continue;  // the clock and the scripts run once per tick
        for (size_t si = 0; si < sets_.size(); ++si) poll(si);
        // STORY_ELAPSED.
        for (size_t si = 0; si < sets_.size(); ++si) {
            sets_[si]->model.service_elapsed();
            collect(si, "clock");
        }
        // Per plot (table order): Lua service, then the active plot's timers and FLAG poll.
        for (size_t si = 0; si < sets_.size(); ++si) {
            Set& s = *sets_[si];
            for (const uint32_t p : s.model.plot_order()) {
                for (Script& sc : s.scripts)
                    if (sc.plot == p && galactic_top) service_script(si, sc, frame, mode_seconds);
                s.model.service_plot(p);
                collect(si, "clock");
            }
            s.model.service_objective_timeouts();
            collect(si, "clock");
        }
    }
    // Script state of objects that left the store (ids are never reused: pruning is order-free).
    lua_->bridge.prune(*store_);
    // Wave 2a: the tactical story's T9, then the planet owners for the next INVASION_BOUNCED test.
    if (tactical_ && tactical_->set) service_tactical(frame);
    if (tactical_) service_sandbox(frame);  // with or without tactical plots
    const auto planets = sim_->planets();
    owner_seen_.resize(planets.size(), -1);
    for (size_t i = 0; i < planets.size(); ++i) owner_seen_[i] = planets[i].owner;
}

std::string StorySession::log_text(std::string_view header) const {
    std::string out;
    if (!header.empty()) out += "# " + std::string(header) + "\n";
    out += "# alamo story log v1: T frame index kind fields | F frame set:seq plot event type [params] reward=type[params] via=cause\n";
    for (size_t i = 0; i < sets_.size(); ++i)
        out += "# plot set " + std::to_string(i) + ": player " + std::to_string(sets_[i]->player) + " " + sets_[i]->file +
               " (" + std::to_string(sets_[i]->model.plot_count()) + " plots, " + std::to_string(sets_[i]->scripts.size()) +
               " scripts)\n";
    for (const std::string& t : tactical_headers_) out += t + "\n";
    for (const std::string& l : lines_) out += l + "\n";
    return out;
}

namespace {
// #151: the save, the reader and the CRC walk the same field lists (story_session_records.hpp).
constexpr auto kEditFields = [](auto& a, auto& e) { story_records::visit(a, e); };

template <class S>  // S: StorySession::Set
story_records::PlotSetFields plot_set_fields(const S& s) {
    return {s.player,       s.number,       s.file, static_cast<uint32_t>(s.model.plot_count()), static_cast<uint32_t>(s.scripts.size()),
            s.credits_seen, s.last_credits, static_cast<uint64_t>(s.fired_seen)};
}

// A plot set: its fields, then its StoryModel (a section in the save, StoryModel::hash in the CRC).
template <class S>
void hash_plot_set(StateHasher& h, const S& s) {
    const story_records::PlotSetFields f = plot_set_fields(s);
    save_io::Hash a(h);
    story_records::visit(a, f);
    s.model.hash(h);
}
template <class S>
void write_plot_set(ByteWriter& w, const S& s) {
    const story_records::PlotSetFields f = plot_set_fields(s);
    save_io::Out a(w);
    story_records::visit(a, f);
    put_section(w, [&s](ByteWriter& sub) { s.model.write(sub); });
}
// The saved plot set as read: its fields (checked against the session's set) and its StoryModel bytes.
struct SetIn : story_records::PlotSetFields {
    std::span<const uint8_t> model;
};
bool read_plot_set(ByteReader& r, SetIn& s) {
    save_io::In a(r);
    story_records::visit(a, static_cast<story_records::PlotSetFields&>(s));
    s.model = r.raw(r.u32());
    return r.ok();
}
}  // namespace

void StorySession::hash(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(sets_.size()));
    for (const auto& s : sets_) hash_plot_set(h, *s);
    h.u32(static_cast<uint32_t>(triggers_.size()));
#if defined(ALAMO_LUA_PLAYERS)
    lua_->players.hash(h);
#endif
    lua_->bridge.hash(h);
    // Wave 2a: only while a tactical plot set is attached (runs without one hash exactly as before).
    if (tactical_ && tactical_->set) {
        hash_plot_set(h, *tactical_->set);
        h.u32(static_cast<uint32_t>(tactical_->pending.size()));
        if (tactical_->bridge) tactical_->bridge->hash(h);
    }
    if (!tactical_map_[0].empty() || !tactical_map_[1].empty()) {  // S4: pending SET_TACTICAL_MAP slots (absent otherwise)
        h.str(tactical_map_[0]);
        h.str(tactical_map_[1]);
    }
    hash_sty1(h);  // STY1 lane B: only once a rule reward changed something
    if (!def_edits_.empty() || random_story_count_ != 0) {  // PICK_PLANET / RANDOM_STORY (absent otherwise)
        h.u32(0x4d435836u);  // "MCX6"
        save_io::Hash a(h);
        a(random_story_count_);
        a.seq(def_edits_, kEditFields);
        if (random_story_count_ != 0) random_story_rng_.hash(h);
    }
    if (!comp_local_.empty() || !comp_other_.empty()) {  // the orbit record (absent while empty)
        h.u32(0x434f4d50u);  // "COMP"
        for (const std::vector<int32_t>* v : {&comp_local_, &comp_other_}) {
            h.u32(static_cast<uint32_t>(v->size()));
            for (const int32_t c : *v) h.i32(c);
        }
    }
}

// ============================================================================================ wave 2a

std::string_view tactical_story_event_name(TacticalStoryEvent e) {
    static constexpr std::string_view kNames[] = {"Destroyed",     "HardpointDestroyed", "Reinforced",   "UnitArrived",
                                                  "FullStop",      "Garrisoned",         "HeroCaptured", "StructureCaptured",
                                                  "UnitCommanded", "UnitGuarding",       "BaseDestroyed", "LoadTacticalMap",
                                                  "SelectUnit",    "ClickGui",           "SpeechDone",   "Generic"};
    const auto i = static_cast<size_t>(e);
    return i < std::size(kNames) ? kNames[i] : std::string_view("?");
}
std::string_view tactical_story_event_type(TacticalStoryEvent e) {
    static constexpr std::string_view kTypes[] = {
        "STORY_TACTICAL_DESTROY", "STORY_ATTACK_HARDPOINT", "STORY_REINFORCE",     "STORY_UNIT_ARRIVED",
        "STORY_FULL_STOP",        "STORY_GARRISON_UNIT",    "STORY_CAPTURE_HERO",  "STORY_CAPTURE_STRUCTURE",
        "STORY_COMMAND_UNIT",     "STORY_GUARD_UNIT",       "STORY_DESTROY_BASE",  "STORY_LOAD_TACTICAL_MAP",
        "STORY_SELECT_UNIT",      "STORY_CLICK_GUI",        "STORY_SPEECH_DONE",  "STORY_GENERIC"};
    const auto i = static_cast<size_t>(e);
    return i < std::size(kTypes) ? kTypes[i] : std::string_view();
}

bool StorySession::battle_attached() const { return tactical_ != nullptr; }

// bkc1 t01 (BKC1_RE_ANSWERS Q1: controller key-down 0x2cbd00 / the Esc tail of 0x61fe0 -> 0x328440).
bool StorySession::esc_goes_to_story() const {
    const lua::PresentationLog& log = lua_->presentation;
    const lua::PresentationState& p = log.state();
    // a Bink movie plays until Stop_Bink_Movie or until its block finishes (PresentationConfig::movie_frames);
    // Play_Bink_Movie's name stays in the state after a natural end, so the block decides. Blocks count in the frames of the
    // story VMs, the host frame of the last service (frame_). Without this the Kessel UM01 intro (BlockOnCommand on two
    // Binks, then Start_Cinematic_Camera) never handed an Esc to Story_Handle_Esc.
    const bool movie_playing = !p.movie.empty() && !(p.movie_block != 0 && log.block_finished(p.movie_block, static_cast<uint32_t>(frame_)));
    return p.camera == lua::CameraMode::Cinematic && !movie_playing;
}

uint32_t StorySession::handle_esc() {
    uint32_t calls = 0;
    auto offer = [&](Set& s) {
        for (const uint32_t p : s.model.plot_order()) {
            if (p >= s.model.plot_count() || !s.model.plot(p).active) continue;
            for (Script& sc : s.scripts) {
                if (sc.plot != p || !sc.vm || !sc.vm->has_function("Story_Handle_Esc")) continue;
                sc.vm->set_time(s.model.time());  // the set's last T9 clock, not the script's last service
                sc.vm->set_frame(s.model.frame());
                std::string err;
                if (!sc.vm->call("Story_Handle_Esc", &err) && !err.empty()) lua_note(sc, err);
                ++calls;
                const auto& errors = sc.vm->errors();
                for (; sc.errors_seen < errors.size(); ++sc.errors_seen) lua_note(sc, errors[sc.errors_seen]);
                collect_set(s, s.number, "esc");
            }
        }
    };
    if (tactical_) {
        if (tactical_->set) offer(*tactical_->set);
    } else {
        for (auto& s : sets_) offer(*s);
    }
    return calls;
}
int32_t StorySession::tactical_player() const { return tactical_ && tactical_->set ? tactical_->set->player : -1; }  // S4
std::string StorySession::tactical_plots_file() const { return tactical_ && tactical_->set ? tactical_->set->file : std::string(); }
const lua::StoryModel* StorySession::tactical_model() const { return tactical_ && tactical_->set ? &tactical_->set->model : nullptr; }
lua::StoryModel* StorySession::tactical_model() { return tactical_ && tactical_->set ? &tactical_->set->model : nullptr; }

bool StorySession::begin_battle(const StoryBattleStart& s, uint64_t frame, std::vector<std::string>* diagnostics) {
    if (tactical_) end_battle(-1, frame);
    frame_ = frame;
    tactical_applied_ = 0;  // a new tactical set: a resumed battle's edits are applied by read() pass 2
    auto note = [diagnostics](std::string m) {
        if (diagnostics) diagnostics->push_back(std::move(m));
    };
    if (resume_tactical_) {
        // N1 stage 2: the battle of a save (rebuilt by the battle host between the load passes). The battle-start
        // trigger, the STORY_*_TACTICAL dispatch and the snapshot already happened in the saved run (battle_ came from
        // the save); the tactical story is attached again and the saved plots reloaded; read() pass 2 restores them.
        const TacticalResume res = std::move(*resume_tactical_);
        resume_tactical_.reset();
        attach_tactical(s, frame);
        // the saved sandbox state
        tactical_->sandbox = res.sandbox;
        tactical_->sandbox_built = res.sandbox_built;
        tactical_->sandbox_player = res.sandbox_player;
        tactical_->sandbox_types.assign(res.sandbox_types.begin(), res.sandbox_types.end());
        tactical_->sandbox_paid = res.sandbox_paid;
        if (!res.has_set) return false;
        if (!s.store || !files_) {
            note("story: the resumed battle's tactical plots " + res.file + " cannot load (no store / file provider)");
            return false;
        }
        if (!load_tactical(res.file, res.player, diagnostics, res.number, true)) return false;  // #954: no script runs
        return res.sandbox_plot.empty() || add_sandbox_plot(res.player, diagnostics, res.number, true, res.sandbox_plot);  // #1214 / #1239
    }
    battle_.reset();
    // Battle snapshot (request order: defender forces, attacker forces, then the starbase / structures).
    auto b = std::make_unique<Battle>();
    std::vector<int32_t> participants;
    if (const galactic::BattleRequest* r = s.request) {
        b->planet = r->info.planet;
        b->kind = static_cast<int32_t>(r->info.kind);
        b->attacker = r->info.attacker;
        b->defender = r->info.defender;
        const objects::ObjectStore& gst = sim_->store();
        auto add = [&](objects::ObjectHandle h, int32_t owner) {
            if (!gst.exists(h)) return;
            const objects::TypeIndex t = gst.type(h);
            if (t >= types_->raw().type_count()) return;
            b->names.emplace_back(owner, type_name_of(*types_, t));
            for (const objects::ListTag* tag : {&objects::tags::Company_Units, &objects::tags::Squadron_Units})  // team members [inferred]
                for (const objects::TypeIndex m : types_->get_type_refs(t, *tag))
                    if (m != objects::kNone && m < types_->raw().type_count()) b->names.emplace_back(owner, type_name_of(*types_, m));
        };
        for (const galactic::BattleForces& f : r->forces) {
            if (std::find(participants.begin(), participants.end(), f.player) == participants.end()) participants.push_back(f.player);
            for (const objects::ObjectHandle h : f.start) add(h, f.player);
            for (const objects::ObjectHandle h : f.reserve) add(h, f.player);
        }
        if (r->starbase) add(r->starbase, gst.exists(r->starbase) ? gst.owner(r->starbase) : r->info.defender);
        for (const objects::ObjectHandle h : r->structures) add(h, gst.exists(h) ? gst.owner(h) : r->info.defender);
        for (const int32_t p : {r->info.defender, r->info.attacker})
            if (p >= 0 && std::find(participants.begin(), participants.end(), p) == participants.end()) participants.push_back(p);
    }
    const bool space = b->kind == static_cast<int32_t>(galactic::ConflictKind::Space);
    // Trigger line + STORY_SPACE/LAND_TACTICAL to the participants' galactic plot sets, at once (legacy docs/re/STORY.md 4.1).
    StoryTrigger t;
    t.frame = frame;
    t.index = static_cast<uint32_t>(triggers_.size());
    t.kind = "BattleStarted";
    t.event.kind = galactic::GalacticEventKind::Count;
    t.event.player = b->attacker;
    t.event.other_player = b->defender;
    t.event.planet = b->planet;
    t.event.value = b->kind;
    t.faction = faction_name(b->attacker);
    t.other_faction = faction_name(b->defender);
    const auto& names = sim_->map().planets.name;
    if (b->planet < names.size()) t.planet = names[b->planet];
    lines_.push_back(t.text());
    triggers_.push_back(t);
    const std::string via = "trigger:BattleStarted#" + std::to_string(t.index);
    const std::string type = space ? "STORY_SPACE_TACTICAL" : "STORY_LAND_TACTICAL";
    std::string plots = s.plots_file;
    int32_t owner = s.local_player;
    int32_t named_by = -1;
    bool linked = false;  // the plots came from a LINK_TACTICAL reward (the story's linked battle, state 9)
    if (s.request) {
        lua::StoryNotification n;
        n.planet = planet_type_name(b->planet);
        n.location = b->kind;
        // Wave 2b (legacy docs/re/SCRIPT_GAPS.md §4.1): single player only; Param2 planets or no battle planet; Param1 = the plots
        // file for the plot's player (the first one fired names the tactical set [port: one tactical plot set]).
        for (size_t si = 0; si < sets_.size() && !s.multiplayer; ++si) {
            Set& set = *sets_[si];
            if (std::find(participants.begin(), participants.end(), set.player) == participants.end()) continue;
            const size_t before = set.model.fired().size();
            set.model.dispatch(type, n);
            const auto& fired = set.model.fired();
            for (size_t i = before; i < fired.size(); ++i) {
                if (fired[i].event_type != type || !plots.empty()) continue;
                const auto& ep = set.model.plot(fired[i].plot).events[fired[i].event].event_params;
                const std::string file = ep.empty() ? std::string() : std::string(ascii_trim(ep[0].text));
                if (!file.empty()) {
                    plots = file;
                    named_by = set.player;
                }
            }
            collect(si, via);
        }
        // A LINK_TACTICAL reward for this planet and kind (Param1 planet, Param2 SPACE / LAND / GROUND, Param7 plots).
        if (plots.empty())
            for (StoryLinkedTactical& l : linked_) {
                if (l.used || l.params.size() < 7 || ascii_trim(l.params[6]).empty()) continue;
                const std::string_view where = ascii_trim(l.params[0]), kind = ascii_trim(l.params[1]);
                const bool kind_ok = space ? ascii_iequals(kind, "SPACE") : (ascii_iequals(kind, "LAND") || ascii_iequals(kind, "GROUND"));
                if (!kind_ok || !(ascii_iequals(where, n.planet) || ascii_iequals(where, t.planet))) continue;
                plots = std::string(ascii_trim(l.params[6]));
                l.used = true;
                linked = true;
                if (l.plot_set >= 0 && static_cast<size_t>(l.plot_set) < sets_.size()) named_by = sets_[static_cast<size_t>(l.plot_set)]->player;
                break;
            }
    }
    if (owner < 0) owner = named_by;
    if (owner < 0)
        for (const auto& set : sets_)
            if (std::find(participants.begin(), participants.end(), set->player) != participants.end()) {
                owner = set->player;
                break;
            }
    if (owner < 0) owner = b->attacker;
    battle_ = std::move(b);
    attach_tactical(s, frame);
    // mcx4 t09 (Q5, battle start 0x28fda0) [H]: the sandbox plot loads in a single-player campaign battle unless the
    // conflict is the story's linked battle; its spawner objectives act in land battles only. [port] the local player's
    // tutorial flag (+0x3C0) is not modelled.
    const bool sandbox = s.request != nullptr && !linked && !s.multiplayer;
    tactical_->sandbox = sandbox && !space;
    tactical_->sandbox_player = sim_->local_player();
    bool loaded = false;
    if (!plots.empty() && s.store) {
        if (!files_) note("story: no file provider for the tactical plots " + plots);
        else loaded = load_tactical(plots, owner, diagnostics);
    }
    // #1214: the sandbox plot itself, in space and on land (its objectives 1 / 3 / 4; SET_SANDBOX_OBJECTIVES fills them).
    // #1239 (0x329530 [H]): on land, when the plot's player (the planet owner [M]) is not the local player and the map
    // has a secondary structure, the land plot instead: sandbox_land_capture.xml for a CAPTURE_POINT structure (0x370320
    // behaviour 0x3d), else sandbox_land_destroy.xml.
    if (sandbox && s.store && files_) {
        const uint32_t sec = s.map_secondary_type < types_->size() ? s.map_secondary_type : UINT32_MAX;
        std::string_view file = "sandbox_standard.xml";
        if (!space && sec != UINT32_MAX && battle_->defender != sim_->local_player()) {
            static const objects::BehaviorTypeId kCapturePoint = objects::behavior_type_id("CAPTURE_POINT");
            file = types_->has_behavior(sec, objects::BehaviorSet::Union, kCapturePoint) ? "sandbox_land_capture.xml"
                                                                                         : "sandbox_land_destroy.xml";
        }
        if (add_sandbox_plot(owner, diagnostics, UINT32_MAX, false, file)) {
            loaded = true;
            if (sec != UINT32_MAX) build_sandbox_objective_2(*tactical_->set, sec);
        }
    }
    return loaded;
}

// #1214 (0x329530, called from the battle start 0x28fda0 [H]): the sandbox plot `kPlot` joins the tactical story table
// (begin_battle picks the file, #1239). [port] the plot joins the battle's one tactical plot set (a set of its own, owned by
// `player`, when the battle has no tactical plots); retail's plot is a plot of the planet owner in the mode's table.
// Data without the file loads nothing.
bool StorySession::add_sandbox_plot(int32_t player, std::vector<std::string>* diagnostics, uint32_t number_override, bool from_save,
                                    std::string_view kPlot) {
    std::vector<uint8_t> bytes;
    if (!files_ || !files_->read("Data\\XML\\" + std::string(kPlot), bytes)) return false;
    if (!tactical_->set && !load_tactical({}, player, diagnostics, number_override, from_save)) return false;
    Set& s = *tactical_->set;
    std::string err;
    if (s.model.add_plot(kPlot, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), true, {}, &err) ==
        UINT32_MAX) {
        if (diagnostics) diagnostics->push_back("story: " + err);
        return false;
    }
    s.sandbox_plot = std::string(kPlot);
    return true;
}

void StorySession::attach_tactical(const StoryBattleStart& s, uint64_t frame) {
    // The tactical story (attached even without plots: end_battle / notify_tactical then do nothing).
    tactical_ = std::make_unique<Tactical>();
    tactical_->store = s.store;
    tactical_->start_frame = frame;
    tactical_->spf = s.seconds_per_frame > 0.0 ? s.seconds_per_frame : 1.0 / 30.0;
    tactical_->side_destroyed = s.side_destroyed;
    tactical_->fog_point_visible = s.fog_point_visible;
    tactical_->fog_object_visible = s.fog_object_visible;
    tactical_->bridge = s.bridge;
    if (!tactical_->bridge) {
        tactical_->own_bridge = std::make_unique<lua::ObjectBridge>();
        tactical_->own_bridge->is_enemy = lua_->bridge.is_enemy;
        tactical_->own_bridge->pipeline = lua_->bridge.pipeline;  // kept current by set_command_pipeline
        tactical_->bridge = tactical_->own_bridge.get();
    }
    if (!tactical_->bridge->parent_store) tactical_->bridge->parent_store = store_;  // Mark_Parent_Mode_Object_For_Death
}

void StorySession::set_text_lookup(std::function<bool(std::string_view id, std::string& out)> fn) {
    text_lookup_ = std::move(fn);
    for (const std::unique_ptr<Set>& set : sets_) set->model.text_lookup = text_lookup_;
    if (tactical_ && tactical_->set) tactical_->set->model.text_lookup = text_lookup_;
}

bool StorySession::load_tactical(const std::string& plots, int32_t player, std::vector<std::string>* diagnostics,
                                 uint32_t number_override, bool from_save) {
    auto set = std::make_unique<Set>();
    set->player = player;
    set->number = number_override != UINT32_MAX ? number_override : static_cast<uint32_t>(sets_.size() + tactical_headers_.size());
    set->file = plots;
    std::string err;
    if (!plots.empty() && !set->model.load_plots(*files_, plots, &err)) {  // "" = a set without plots (#1214 sandbox)
        if (diagnostics) diagnostics->push_back("story: " + err);
        return false;
    }
    if (diagnostics)
        for (const std::string& w : set->model.warnings()) diagnostics->push_back("story " + plots + ": " + w);
    // The tactical story shares the galactic flag table (legacy docs/re/STORY.md §0 [H]): a mission's SET_FLAG <mission>_WIN is what the
    // campaign plot's STORY_FLAG waits for.
    if (!sets_.empty()) {
        set->model.share_flags(sets_.front()->model);
        set->model.share_holocron(sets_.front()->model);  // the holocron list is global too (GALACTIC_DIALOGS §2.8)
    }
    set->model.set_player(player);
    set->model.faction_of = faction_resolver(*sim_);  // wave 2b
    set->model.text_lookup = text_lookup_;            // Lua Add_Dialog_Text
    // Wave 2b: COMMAND_UNIT (legacy docs/re/SCRIPT_GAPS.md §4.3) - a live object of that type strictly within range of the point.
    set->model.objects_within = [this](std::string_view type, double x, double y, double z, double range) {
        const objects::ObjectStore* st = tactical_ ? tactical_->store : nullptr;
        if (!st) return false;
        for (const objects::ObjectHandle h : st->all_objects()) {
            if (!st->alive(h) || !ascii_iequals(type_name_of(*types_, st->type(h)), type)) continue;
            const Vec3 p = st->position(h);
            const double dx = p.x - x, dy = p.y - y, dz = p.z - z;
            if (dmath::sqrt(dx * dx + dy * dy + dz * dz) < range) return true;
        }
        return false;
    };
    Set* raw = set.get();
    set->model.on_reward = [this, raw](uint32_t, uint32_t, const std::string& type, const std::vector<lua::StoryParam>& params) {
        std::vector<std::string> rp;
        for (size_t i = 0; i < params.size(); ++i) rp.push_back(param_text(params, i));
        apply_reward(*raw, type, rp);
    };
    tactical_->set = std::move(set);
    Set& s = *tactical_->set;
    for (uint32_t p = 0; p < s.model.plot_count(); ++p) {
        const std::string& script = s.model.plot(p).lua_script;
        if (script.empty()) continue;
        Script sc;
        sc.plot = p;
        sc.name = script;
        lua::LuaHost host;
        host.store = tactical_->store;
        host.types = types_;
        host.rng = rng_;
        host.files = files_;
        host.campaign = true;
        lua::LuaVmOptions opt;
        opt.script_name = script;
        sc.vm = std::make_unique<lua::LuaVm>(host, opt);
        lua::attach_story(*sc.vm, &s.model);
#if defined(ALAMO_LUA_PLAYERS)
        lua::attach_player_world(*sc.vm, &lua_->players);
#endif
        lua::attach_object_bridge(*sc.vm, tactical_->bridge);
        lua::attach_presentation(*sc.vm, &lua_->presentation);
        if (global_values_) lua::attach_global_values(*sc.vm, global_values_);  // Int-final
        if (from_save) {  // #954: the instance a load fills (LUA_SAVE §4.1): attachments only, nothing run
            sc.from_save = true;
            s.model.set_script_vm(p, sc.vm.get());
            s.scripts.push_back(std::move(sc));
            continue;
        }
        std::string e;
        ++script_runs_;
        if (!sc.vm->require(script, &e)) lua_note(sc, "require: " + e);
        else if (++script_runs_, !sc.vm->call("Base_Definitions", &e)) lua_note(sc, "Base_Definitions: " + e);
        ++script_runs_;
        if (sc.vm->create_thread("main") < 0) lua_note(sc, "no main()");
        s.model.set_script_vm(p, sc.vm.get());
        s.scripts.push_back(std::move(sc));
        collect_set(s, s.number, "load");
        start_threads_at_load(s, s.number, s.scripts.back(), 0.0);  // tactical story time starts at 0
    }
    tactical_headers_.push_back("# tactical plot set " + std::to_string(s.number) + ": player " + std::to_string(player) + " " +
                                plots + " (" + std::to_string(s.model.plot_count()) + " plots, " +
                                std::to_string(s.scripts.size()) + " scripts) from frame " + std::to_string(frame_));
    return true;
}

void StorySession::end_battle(int32_t winner, uint64_t frame) {
    if (!tactical_) return;
    frame_ = frame;
    StoryTrigger t;
    t.frame = frame;
    t.index = static_cast<uint32_t>(triggers_.size());
    t.kind = "BattleEnded";
    t.event.kind = galactic::GalacticEventKind::Count;
    t.event.player = winner;
    t.faction = faction_name(winner);
    lines_.push_back(t.text());
    triggers_.push_back(t);
    if (tactical_->set) {
        Set& s = *tactical_->set;
        // Pending notifications of the last tick first, then VICTORY (Param1 = winner faction names).
        route_tactical(frame);
        const double secs = lua::StoryModel::t9_seconds(frame - tactical_->start_frame, static_cast<float>(tactical_->spf));
        s.model.set_clock(static_cast<uint32_t>(frame), secs, false);
        lua::StoryNotification n;
        n.name = t.faction;
        s.model.dispatch("STORY_VICTORY", n);
        collect_set(s, s.number, "trigger:BattleEnded#" + std::to_string(t.index));
        for (const Script& sc : s.scripts) {
            const auto& errors = sc.vm->errors();
            for (size_t i = sc.errors_seen; i < errors.size(); ++i) lua_note(sc, errors[i]);
        }
    }
    route_corruption_mission(winner, frame);  // wave 2b
    // The tactical plots go: holocron records of their events keep a copy of their dialog lines [port].
    if (tactical_->set) tactical_->set->model.holocron().detach(&tactical_->set->model);
    drop_tactical_edits();  // the battle's PICK_PLANET / RANDOM_STORY edits go with its plot set
    tactical_.reset();
}

void StorySession::set_corruption_mission(int32_t player, int32_t corruption_type) {
    corruption_player_ = player < 0 ? -1 : player;
    corruption_type_ = player < 0 ? -1 : corruption_type;
}

// Wave 2b (legacy docs/re/SCRIPT_GAPS.md §4.7, GMM battle end 0x28bf10): a pending corruption mission ends with the battle - the
// corrupting player won: corruption applied (0x3f6810) + STORY_CORRUPTION_TACTICAL_COMPLETE, else _FAILED; both with
// (battle planet, type) to the galactic story manager; then the mission is cleared. [port] the player stat and the
// local-player message are not modelled.
void StorySession::route_corruption_mission(int32_t winner, uint64_t frame) {
    if (corruption_player_ < 0) return;
    const int32_t player = corruption_player_, type = corruption_type_;
    corruption_player_ = corruption_type_ = -1;
    const PlanetIndex planet = battle_ ? battle_->planet : kInvalidPlanet;
    const bool won = winner == player;
    if (won && planet < sim_->planets().size() && type >= 0 && type < 8)  // GRC 4.3: timed gain over GMM +0x1FC (5 s)
        sim_->begin_corruption_gain(planet, static_cast<int8_t>(type), player, 5.0f);
    StoryTrigger t;
    t.frame = frame;
    t.index = static_cast<uint32_t>(triggers_.size());
    t.kind = won ? "CorruptionMissionComplete" : "CorruptionMissionFailed";
    t.event.kind = galactic::GalacticEventKind::Count;
    t.event.player = player;
    t.event.planet = planet;
    t.event.value = type;
    t.faction = faction_name(player);
    const auto& names = sim_->map().planets.name;
    if (planet < names.size()) t.planet = names[planet];
    lines_.push_back(t.text());
    triggers_.push_back(t);
    lua::StoryNotification n;
    n.planet = planet_type_name(planet);
    n.value = type;
    n.owner = player;
    const std::string kind = won ? "STORY_CORRUPTION_TACTICAL_COMPLETE" : "STORY_CORRUPTION_TACTICAL_FAILED";
    for (size_t si = 0; si < sets_.size(); ++si) {
        sets_[si]->model.dispatch(kind, n);
        collect(si, "trigger:" + t.kind + "#" + std::to_string(t.index));
    }
}

void StorySession::notify_tactical(const TacticalStoryNotification& n) {
    if (!tactical_ || !tactical_->set || tactical_story_event_type(n.kind).empty()) return;
    const objects::ObjectStore* st = tactical_->store;
    const objects::ObjectHandle h = (st && n.object != 0) ? st->find(n.object) : objects::ObjectHandle{};
    const bool live = st && h && st->exists(h);  // #21 (C6011): h is set only with st
    const objects::ObjectHandle oh = (st && n.other != 0) ? st->find(n.other) : objects::ObjectHandle{};
    const bool other_live = st && oh && st->exists(oh);
    Tactical::Pending p;
    p.kind = n.kind;
    std::string name = n.name;
    if (name.empty() && live) name = type_name_of(*types_, st->type(h));
    int32_t owner = n.player >= 0 ? n.player : (live ? st->owner(h) : -1);
    if (n.kind == TacticalStoryEvent::HardpointDestroyed)  // the attacker's side is filtered [inferred]
        owner = other_live ? st->owner(oh) : n.player;
    if (other_live) p.target = type_name_of(*types_, st->type(oh));
    p.distance = n.distance;
    if (n.has_position) {  // wave 2b: COMMAND_UNIT destination (else the `other` object's position [port])
        p.has_position = true;
        p.x = n.x;
        p.y = n.y;
        p.z = n.z;
    } else if (n.kind == TacticalStoryEvent::UnitCommanded && other_live) {
        const Vec3 o = st->position(oh);
        p.has_position = true;
        p.x = o.x;
        p.y = o.y;
        p.z = o.z;
    }
    p.owner = owner;
    if (n.kind == TacticalStoryEvent::Destroyed && live) p.heroes = hero_names(*types_, st->type(h));
    StoryTrigger& t = p.trigger;
    t.kind = "Tac" + std::string(tactical_story_event_name(n.kind));
    t.event.kind = galactic::GalacticEventKind::Count;
    t.event.player = owner;
    t.event.object = n.object;
    t.event.value = static_cast<int32_t>(n.kind);
    t.type = name;
    t.faction = faction_name(owner);
    if (!p.target.empty()) t.units.push_back(p.target);
    tactical_->pending.push_back(std::move(p));
}

void StorySession::planet_destroyed_in_battle(PlanetIndex planet, int32_t destroyer, uint64_t frame) {
    if (planet >= sim_->planets().size()) return;
    if (destroyed_init_) {  // the galactic poll must not raise it later
        if (destroyed_seen_.size() < sim_->planets().size()) destroyed_seen_.resize(sim_->planets().size(), 0);
        destroyed_seen_[planet] = sim_->planets()[planet].destroyed ? 1 : 0;
    }
    if (!tactical_ || !tactical_->set) return;
    Set& s = *tactical_->set;
    StoryTrigger t;  // 0x3f76c0 -> 0x32a7a0 on the tactical manager: dispatched at once (0x32e5f0)
    t.kind = "TacPlanetDestroyed";
    t.frame = frame;
    t.index = static_cast<uint32_t>(triggers_.size());
    t.event.kind = galactic::GalacticEventKind::Count;
    t.event.planet = planet;
    t.event.player = destroyer;
    const auto& names = sim_->map().planets.name;
    if (planet < names.size()) t.planet = names[planet];
    t.faction = faction_name(destroyer);
    lines_.push_back(t.text());
    triggers_.push_back(t);
    lua::StoryNotification n;
    n.owner = destroyer;
    n.owner_neutral = destroyer >= 0 && destroyer == sim_->neutral_player();
    n.planet = planet_type_name(planet);
    n.has_object = true;
    n.no_fleet = true;  // mcx6 t03 [M]
    orbit_names(planet, n.orbit_units);
    s.model.dispatch("STORY_PLANET_DESTROYED", n);
    collect_set(s, s.number, "trigger:" + t.kind + "#" + std::to_string(t.index));
}

// Queued notify_tactical() notifications -> the tactical plot set ("the running mode's story manager").
void StorySession::route_tactical(uint64_t frame) {
    Tactical& tac = *tactical_;
    Set& s = *tac.set;
    std::vector<Tactical::Pending> batch;
    batch.swap(tac.pending);
    for (Tactical::Pending& p : batch) {
        p.trigger.frame = frame;
        p.trigger.index = static_cast<uint32_t>(triggers_.size());
        lines_.push_back(p.trigger.text());
        triggers_.push_back(p.trigger);
        lua::StoryNotification n;
        n.name = p.trigger.type;
        n.owner = p.owner;
        n.owner_neutral = p.owner >= 0 && p.owner == sim_->neutral_player();
        n.has_object = p.owner >= 0;
        n.target = p.target;
        n.distance = p.distance;
        n.has_position = p.has_position;
        n.x = p.x;
        n.y = p.y;
        n.z = p.z;
        const std::string via = "trigger:" + p.trigger.kind + "#" + std::to_string(p.trigger.index);
        // S4 (legacy docs/re/L1_S4_REMAINING.md §4.2): CAPTURE_STRUCTURE data1 = the structure, data2 = the new owner's faction.
        if (p.kind == TacticalStoryEvent::StructureCaptured) n.faction = faction_name(p.owner);
        if (p.kind == TacticalStoryEvent::BaseDestroyed || p.kind == TacticalStoryEvent::LoadTacticalMap)
            n.params.push_back(lua::StoryParam::of_text(n.name));  // generic rule, Param1 = the name
        s.model.dispatch(tactical_story_event_type(p.kind), n);
        collect_set(s, s.number, via);
        for (const std::string& hero : p.heroes) {  // a named hero died: DEFEAT_HERO (wave 1 rule)
            lua::StoryNotification d = n;
            d.name = hero;
            s.model.dispatch("STORY_DEFEAT_HERO", d);
            collect_set(s, s.number, via);
        }
    }
}

// Tactical T9 (legacy docs/re/STORY.md 4.1 on the tactical story manager): queued notifications, ELAPSED, per plot Lua +
// timers + FLAG, UNIT_PROXIMITY, CHECK_DESTROYED, OBJECTIVE_TIMEOUT.
void StorySession::service_tactical(uint64_t frame) {
    Tactical& tac = *tactical_;
    Set& s = *tac.set;
    const double secs = lua::StoryModel::t9_seconds(frame - tac.start_frame, static_cast<float>(tac.spf));
    s.model.set_clock(static_cast<uint32_t>(frame), secs, false);
    route_tactical(frame);
    s.model.service_elapsed();
    collect_set(s, s.number, "clock");
    for (const uint32_t p : s.model.plot_order()) {
        for (Script& sc : s.scripts)
            if (sc.plot == p) service_script_in(s, s.number, sc, frame, secs);
        s.model.service_plot(p);
        collect_set(s, s.number, "clock");
    }
    poll_tactical();
    s.model.service_objective_timeouts();
    collect_set(s, s.number, "clock");
    if (tac.own_bridge && tac.store) tac.own_bridge->prune(*tac.store);
}

// mcx4 t09 (MCX4_GAL2_RE_ANSWERS Q5) [H]: the sandbox plot's Sandbox_Set_Sandbox_Objectives fires at STORY_ELAPSED 2 s;
// SET_SANDBOX_OBJECTIVES (0x32bd10) keeps the first spawner of each type in the spawner list (0x5315e0) and, for each one
// hostile to the local player (relation enemy) whose type has an Enemy_Spawn_Text, adds <T>_00 CHECK_DESTROYED
// DESTROY_ALL_INDIGENOUS_SPAWNERS T and <T>_01 STORY_TRIGGER with the CREDITS reward Indigenous_Spawn_Destruction_Reward.
// Each T9 the pair fires once no live spawner of type T is left (whoever destroyed them) and pays the plot's player,
// the local player, Add_Credits with notify on - once per type. [M] the new events are polled from the next T9.
void StorySession::service_sandbox(uint64_t frame) {
    Tactical& tac = *tactical_;
    if (!tac.sandbox || !tac.store || tac.sandbox_player < 0) return;
    const objects::ObjectStore& st = *tac.store;
    static const objects::BehaviorTypeId kSpawner = objects::behavior_type_id("SPAWN_INDIGENOUS_UNITS");
    if (!tac.sandbox_built) {
        if (lua::StoryModel::t9_seconds(frame - tac.start_frame, static_cast<float>(tac.spf)) < 2.0) return;
        tac.sandbox_built = true;
        // #1239 (0x32bd10, decompiled.c 560945-561055 [H]): the objective-list lines, through 0x326460 (the list Lua
        // Add_Objective(text, battle_info) writes; its 4th argument is battle_info).
        lua::StoryModel* model = tac.set ? &tac.set->model : nullptr;
        const int32_t local = tac.sandbox_player;
        // #1347 (decompiled.c 560898 [H]): the first line (battle info), the current weather record's Objective_Text
        // (0x468940 on the weather state DAT_140b30b40: the current type's record above intensity 0.5, else the first,
        // clear one). Not in space (the builder's game-mode 2 branch clears the flag [M: 2 = space]). 0x326460 adds no
        // line for an empty text (FoC's clear has none).
        if (model && weather_objective_ && battle_ && battle_->kind != 2) {
            const std::string w = weather_objective_();
            if (!w.empty()) model->add_objective(w, true);
        }
        // The credit-bonus line (battle info): when the battle planet's owner is not the local player and the local player
        // was not paid that planet type's capture bonus yet (player +0x298 list, 0x2825b0). The drawn text formats the
        // type's Planet_Capture_Bonus_Reward into TEXT_TACTICAL_PLANETARY_CREDIT_BONUS (0x22b30, %d).
        if (model && battle_ && battle_->planet < sim_->planets().size() && static_cast<size_t>(local) < sim_->players().size()) {
            const galactic::PlanetState& pl = sim_->planets()[battle_->planet];
            const std::vector<uint32_t>& paid = sim_->players()[static_cast<size_t>(local)].capture_bonus_types;
            if (pl.owner != local && std::find(paid.begin(), paid.end(), pl.type) == paid.end())
                model->add_objective("TEXT_TACTICAL_PLANETARY_CREDIT_BONUS", true);
        }
        // The spawn-text lines: per first spawner of a type, the type's Friendly_Spawn_Text (0x371b20, +0x19d8) when it is
        // allied with the local player (0x39a2c0), else its Enemy_Spawn_Text (0x371a90, +0x19f0); entry [i] clamped to the
        // last, i = the local player's faction index [M: the index argument is a register the decompile drops; FoC's
        // "TEXT_DUMMY E_WOOKIEE U_WOOKIEE" fits Rebel 0 / Empire 1 / Underworld 6]. An empty text adds no line; the line is
        // battle info unless the spawner is an enemy (0x39a4e0), whose line is a numbered objective.
        const uint32_t faction = static_cast<size_t>(local) < sim_->players().size() ? sim_->players()[static_cast<size_t>(local)].faction : 0u;
        std::vector<objects::TypeIndex> seen;
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (!st.alive(h) || !st.has_behavior(h, kSpawner)) continue;
            const objects::TypeIndex t = st.type(h);
            if (std::find(seen.begin(), seen.end(), t) != seen.end()) continue;
            seen.push_back(t);
            const galactic::Relation rel = sim_->relation(local, st.owner(h));
            if (model && t < types_->raw().type_count()) {
                const bool allied = rel == galactic::Relation::Self || rel == galactic::Relation::Ally;
                const std::string_view raw = allied ? types_->get(t, objects::tags::Friendly_Spawn_Text)  // ledger: consumes GameObjectType.Friendly_Spawn_Text
                                                    : types_->get(t, objects::tags::Enemy_Spawn_Text);
                std::vector<std::string_view> entries;
                size_t i = 0;
                while (i < raw.size()) {
                    while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t' || raw[i] == ',' || raw[i] == '\r' || raw[i] == '\n')) ++i;
                    const size_t b = i;
                    while (i < raw.size() && !(raw[i] == ' ' || raw[i] == '\t' || raw[i] == ',' || raw[i] == '\r' || raw[i] == '\n')) ++i;
                    if (i > b) entries.push_back(raw.substr(b, i - b));
                }
                if (!entries.empty())
                    model->add_objective(entries[std::min<size_t>(faction, entries.size() - 1)], rel != galactic::Relation::Enemy);
            }
            if (rel != galactic::Relation::Enemy) continue;
            if (t >= types_->raw().type_count() || ascii_trim(types_->get(t, objects::tags::Enemy_Spawn_Text)).empty()) continue;
            tac.sandbox_types.push_back(t);
        }
        tac.sandbox_paid.assign(tac.sandbox_types.size(), 0);
        return;
    }
    for (size_t i = 0; i < tac.sandbox_types.size(); ++i) {
        if (tac.sandbox_paid[i]) continue;
        bool live = false;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && st.type(h) == tac.sandbox_types[i] && st.has_behavior(h, kSpawner)) {
                live = true;
                break;
            }
        if (live) continue;
        tac.sandbox_paid[i] = 1;
        sim_->add_credits(tac.sandbox_player, static_cast<float>(sim_->rules().constants.indigenous_spawn_destruction_reward), true);
    }
}

namespace {
// #1214: an event of the plot `plot_name` gets parameter `index` (0 = Param1) set to `text`, as the original's event
// parameter setter (vf +0x10) and Reward_Param1 (+0x50) writes do. Recorded as a script edit (lua_edits), so the save keeps
// the definition. False when the plot has no such event (retail skips a null lookup).
bool set_plot_param(lua::StoryModel& m, std::string_view plot_name, std::string_view event, bool reward, size_t index,
                    const std::string& text) {
    for (uint32_t p = 0; p < m.plot_count(); ++p) {
        lua::StoryPlot& plot = m.plot(p);
        if (plot.name != plot_name) continue;
        const uint32_t e = m.find_event(p, event);
        if (e == UINT32_MAX) return false;
        std::vector<lua::StoryParam>& v = reward ? plot.events[e].reward_params : plot.events[e].event_params;
        if (v.size() <= index) v.resize(index + 1);
        v[index] = lua::StoryParam::of_text(text);
        if (!reward) plot.state[e].countdowns.clear();
        ++plot.state[e].lua_edits;
        return true;
    }
    return false;
}
}  // namespace

// #1239: objective 2 of SET_SANDBOX_OBJECTIVES 0x32bd10 (decompiled.c 560345-560420) [H]. The map's secondary structure
// type (DAT_140b30570) with a non-empty Secondary_Objective text: the text into Sandbox_Objective_2 and _2_Complete's
// Reward_Param1, the type name into _2_Complete's Event_Param1, then for a CAPTURE_POINT type (behaviour 0x3d) the local
// faction name into Event_Param2 (STORY_CAPTURE_STRUCTURE), else "1" into Event_Param3 (STORY_TACTICAL_DESTROY). An
// event the plot does not have is skipped (sandbox_standard.xml has no objective 2). [port] written when the plot
// loads, not at the reward: the type is a map-load fact the battle save does not keep, and the objective 2 events
// cannot fire before the reward's Sandbox_Objective_1; the edits are saved with the plot (StoryEventState::lua_edits).
void StorySession::build_sandbox_objective_2(Set& s, uint32_t secondary_type) {
    if (s.sandbox_plot.empty() || secondary_type >= types_->size()) return;
    // ledger: consumes GameObjectType.Secondary_Objective
    const std::string text(ascii_trim(types_->get(secondary_type, objects::tags::Secondary_Objective)));
    if (text.empty()) return;
    static const objects::BehaviorTypeId kCapturePoint = objects::behavior_type_id("CAPTURE_POINT");
    const bool capture = types_->has_behavior(secondary_type, objects::BehaviorSet::Union, kCapturePoint);
    lua::StoryModel& m = s.model;
    const std::string& plot = s.sandbox_plot;
    set_plot_param(m, plot, "Sandbox_Objective_2", true, 0, text);
    if (set_plot_param(m, plot, "Sandbox_Objective_2_Complete", true, 0, text)) {
        set_plot_param(m, plot, "Sandbox_Objective_2_Complete", false, 0, type_name_of(*types_, secondary_type));
        if (capture) set_plot_param(m, plot, "Sandbox_Objective_2_Complete", false, 1, faction_name(sim_->local_player()));
        else set_plot_param(m, plot, "Sandbox_Objective_2_Complete", false, 2, "1");
    }
}

// #1214: SET_SANDBOX_OBJECTIVES 0x32bd10 (decompiled.c 559917-561520) [H unless marked], the parts after the spawners:
//  * Objective 1: text TEXT_TACTICAL_PRIMARY_<LAND|SPACE>_<ATTACK|DEFEND> (0x327e00: _DEFEND when the plot's player, set
//    by 0x329530 from the battle start, is the local player; that player is the planet owner [M]) into the Reward_Param1
//    of Sandbox_Objective_1 and _1_Complete, and the local player's faction name into _1_Complete's Event_Param1
//    (STORY_VICTORY). Objective 2 (the map's secondary structure) is build_sandbox_objective_2 (#1239).
//  * Leaders: GameConstants Good_ / Evil_Side_Leader_Name and every Corrupt_Side_Leader_Name entry. Present: in space,
//    some object of the battle of that type (retail walks the fleets' contents, [port] every live object); on land
//    only the evil and corrupt leaders are looked for (a live object of the type), the good leader never.
//    Nothing more unless a leader is present.
//  * Protect gate: the opponent's SUB_TACTICAL_ENEMY_LEADER record (0x342d10 type 0x11), copied at the battle start from
//    its galactic Galactic_Kill_Enemy_Leader record and leader list. None: no protect objective. An empty list
//    protects every own leader present; [port] the port has no Victory_Leader_Names list (no shipped campaign sets one),
//    so a record always means the empty list.
//  * Local side by faction name (Good / Evil_Side_Name, else corrupt). Objective 3 (protect, own leader present and
//    gated): PROTECT_GOOD_LEADER / PROTECT_EVIL_LEADER / PROTECT_CORUPT_LEADER (sic). Objective 4 (kill, every enemy
//    leader present, ungated; the last text wins, the names add up): good side - evil KILL_EVIL_LEADER, corrupt
//    KILL_CORRUPT_LEADER; evil side - good KILL_EVIL_LEADER (sic), corrupt KILL_CORRUPT_LEADER; corrupt side - good and
//    evil KILL_EVIL_LEADER. Only Corrupt_Side_Leader_Name[0] is ever written as a corrupt name.
//  * Writes: objective 3 - Sandbox_Objective_3 / _3_Complete / _3_Failed Reward_Param1 = text, _3_Failed Event_Param1 =
//    the names, Event_Param3 = "1", then Sandbox_Objective_3_Enable fires; objective 4 - Sandbox_Objective_4 /
//    _4_Complete Reward_Param1 = text, _4_Complete Event_Param1 = the names, Event_Param3 = "1", then
//    Sandbox_Objective_4_Enable fires.
void StorySession::build_sandbox_objectives(Set& s) {
    if (!tactical_ || !tactical_->store || !battle_ || s.sandbox_plot.empty()) return;
    const std::string& plot = s.sandbox_plot;
    lua::StoryModel& m = s.model;
    const galactic::EconomyConstants& c = sim_->rules().constants;
    const objects::ObjectStore& st = *tactical_->store;
    const int32_t local = sim_->local_player();
    const bool space = battle_->kind == 2;
    const std::string local_faction = faction_name(local);
    // Objective 1
    const std::string win = std::string("TEXT_TACTICAL_PRIMARY_") + (space ? "SPACE" : "LAND") +
                            (battle_->defender == local ? "_DEFEND" : "_ATTACK");
    set_plot_param(m, plot, "Sandbox_Objective_1", true, 0, win);
    if (set_plot_param(m, plot, "Sandbox_Objective_1_Complete", true, 0, win))
        set_plot_param(m, plot, "Sandbox_Objective_1_Complete", false, 0, local_faction);
    // Leader presence
    const auto present = [&](std::string_view leader) {
        if (leader.empty()) return false;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && ascii_iequals(type_name_of(*types_, st.type(h)), leader)) return true;
        return false;
    };
    const bool good = space && present(c.good_side_leader_name);
    const bool evil = present(c.evil_side_leader_name);
    bool corrupt = false;
    for (const std::string& n : c.corrupt_side_leader_names) corrupt = corrupt || present(n);
    if (!good && !evil && !corrupt) return;
    // Protect gate: the opponent (conflict +4 / +8: the other one of the local player's) has the 0x11 record.
    const int32_t opponent = local == battle_->attacker ? battle_->defender : battle_->attacker;
    bool gate = false;
    for (const galactic::VictoryRecord& r : sim_->victory_records())
        gate = gate || (r.player == opponent && r.type == galactic::VictoryCondition::KillEnemyLeader);
    const std::string corrupt0 = c.corrupt_side_leader_names.empty() ? std::string() : c.corrupt_side_leader_names.front();
    std::string protect, kill;
    std::vector<std::string> own, enemy;
    const auto kill_add = [&](const char* text, const std::string& name) {
        kill = text;
        enemy.push_back(name);
    };
    if (ascii_iequals(local_faction, c.good_side_name)) {
        if (good && gate) {
            protect = "TEXT_TACTICAL_PRIMARY_PROTECT_GOOD_LEADER";
            own.push_back(c.good_side_leader_name);
        }
        if (evil) kill_add("TEXT_TACTICAL_PRIMARY_KILL_EVIL_LEADER", c.evil_side_leader_name);
        if (corrupt) kill_add("TEXT_TACTICAL_PRIMARY_KILL_CORRUPT_LEADER", corrupt0);
    } else if (ascii_iequals(local_faction, c.evil_side_name)) {
        if (evil && gate) {
            protect = "TEXT_TACTICAL_PRIMARY_PROTECT_EVIL_LEADER";
            own.push_back(c.evil_side_leader_name);
        }
        if (good) kill_add("TEXT_TACTICAL_PRIMARY_KILL_EVIL_LEADER", c.good_side_leader_name);
        if (corrupt) kill_add("TEXT_TACTICAL_PRIMARY_KILL_CORRUPT_LEADER", corrupt0);
    } else {
        if (corrupt && gate) {
            protect = "TEXT_TACTICAL_PRIMARY_PROTECT_CORUPT_LEADER";
            own.push_back(corrupt0);
        }
        if (good) kill_add("TEXT_TACTICAL_PRIMARY_KILL_EVIL_LEADER", c.good_side_leader_name);
        if (evil) kill_add("TEXT_TACTICAL_PRIMARY_KILL_EVIL_LEADER", c.evil_side_leader_name);
    }
    const auto joined = [](const std::vector<std::string>& v) {
        std::string out;
        for (const std::string& n : v) out += (out.empty() ? "" : " ") + n;
        return out;
    };
    if (!protect.empty()) {
        set_plot_param(m, plot, "Sandbox_Objective_3", true, 0, protect);
        set_plot_param(m, plot, "Sandbox_Objective_3_Complete", true, 0, protect);
        if (set_plot_param(m, plot, "Sandbox_Objective_3_Failed", true, 0, protect)) {
            set_plot_param(m, plot, "Sandbox_Objective_3_Failed", false, 0, joined(own));
            set_plot_param(m, plot, "Sandbox_Objective_3_Failed", false, 2, "1");
        }
        m.trigger_event_by_name("Sandbox_Objective_3_Enable");
    }
    if (!kill.empty()) {
        set_plot_param(m, plot, "Sandbox_Objective_4", true, 0, kill);
        if (set_plot_param(m, plot, "Sandbox_Objective_4_Complete", true, 0, kill)) {
            set_plot_param(m, plot, "Sandbox_Objective_4_Complete", false, 0, joined(enemy));
            set_plot_param(m, plot, "Sandbox_Objective_4_Complete", false, 2, "1");
        }
        m.trigger_event_by_name("Sandbox_Objective_4_Enable");
    }
}

// UNIT_PROXIMITY (legacy docs/re/STORY.md 4.1 step 4) and CHECK_DESTROYED (step 5) polls - wave 2b: the original rules
// (legacy docs/re/SCRIPT_GAPS.md §4.8), see the comments inside.
void StorySession::poll_tactical() {
    Tactical& tac = *tactical_;
    Set& s = *tac.set;
    const objects::ObjectStore* st = tac.store;
    if (!st) return;
    const int32_t local = s.player;
    auto upper_eq = [](std::string_view a, std::string_view b) { return ascii_iequals(a, b); };
    auto in_list = [&](std::string_view list, std::string_view name) {
        std::string_view rest = list;
        while (!rest.empty()) {
            while (!rest.empty() && (rest.front() == ',' || rest.front() == ' ' || rest.front() == '\t' || rest.front() == '\r' ||
                                     rest.front() == '\n'))
                rest.remove_prefix(1);
            size_t k = 0;
            while (k < rest.size() && rest[k] != ',' && rest[k] != ' ' && rest[k] != '\t' && rest[k] != '\r' && rest[k] != '\n') ++k;
            if (k && upper_eq(rest.substr(0, k), name)) return true;
            rest.remove_prefix(k);
        }
        return false;
    };
    auto param = [](const lua::StoryEventDef& d, size_t i) -> std::string_view {
        return i < d.event_params.size() ? ascii_trim(d.event_params[i].text) : std::string_view();
    };
    // A copy: a fired event's reward / Story_Event_Trigger may create or destroy objects.
    const auto span = st->all_objects();
    const std::vector<objects::ObjectHandle> all(span.begin(), span.end());
    // UNIT_PROXIMITY (0x455480 / 0x452030): every local-player object without PROJECTILE is a candidate (Param1
    // empty: any; else its type must be listed); for each Param2 TYPE name (no hint lookup), every live object of
    // that type: fire when the 3D distance is strictly below Param3.
    s.model.poll("STORY_UNIT_PROXIMITY", [&](const lua::StoryEventDef& d) {
        const std::string_view units = param(d, 0), targets = param(d, 1);
        const double range = std::atof(std::string(param(d, 2)).c_str());
        if (targets.empty()) return false;
        for (const objects::ObjectHandle uh : all) {
            if (!st->alive(uh) || st->owner(uh) != local || st->has_behavior(uh, objects::beh::Projectile)) continue;
            if (!units.empty() && !in_list(units, type_name_of(*types_, st->type(uh)))) continue;
            const Vec3 up = st->position(uh);
            for (const objects::ObjectHandle th : all)
                if (st->alive(th) && in_list(targets, type_name_of(*types_, st->type(th))) && dist3(up, st->position(th)) < range)
                    return true;
        }
        return false;
    });
    collect_set(s, s.number, "poll");
    // CHECK_DESTROYED (vf2 0x463c90 / vf3 0x453ce0): Param1 = ONE faction name -> the first player of that faction
    // (unknown: never fires); Param2 = DESTROY_ALL 1 / DESTROY_ALL_UNITS 2 / DESTROY_ALL_STRUCTURES 3 /
    // DESTROY_ALL_INDIGENOUS_SPAWNERS 4; Param3 = the spawner type (4). Fire when:
    //   1: the player has no live SELECTABLE object (counting type 0x372230 [M]: every type);
    //   2: the same, DUMMY_LAND_BASE_LEVEL_COMPONENT objects ignored;
    //   3: the player has no DUMMY_LAND_BASE_LEVEL_COMPONENT object, or exactly one and it is dying;
    //   4: no live indigenous spawner (the global list 0x140a43690 [M]: objects with SPAWN_INDIGENOUS_UNITS) of type
    //      Param3 (no Param3: any live spawner blocks).
    static const objects::BehaviorTypeId kBaseComponent = objects::behavior_type_id("DUMMY_LAND_BASE_LEVEL_COMPONENT");
    static const objects::BehaviorTypeId kSpawner = objects::behavior_type_id("SPAWN_INDIGENOUS_UNITS");
    auto no_selectable = [&](int32_t player, bool units_only) {
        if (tac.side_destroyed) return tac.side_destroyed(player, units_only);  // [port] host override
        for (const objects::ObjectHandle h : all) {
            if (!st->alive(h) || st->owner(h) != player || !st->has_behavior(h, objects::beh::Selectable)) continue;
            if (units_only && st->has_behavior(h, kBaseComponent)) continue;
            return false;
        }
        return true;
    };
    s.model.poll("STORY_CHECK_DESTROYED", [&](const lua::StoryEventDef& d) {
        const std::string_view kw = param(d, 1);
        const int32_t mode = ascii_iequals(kw, "DESTROY_ALL") ? 1 : ascii_iequals(kw, "DESTROY_ALL_UNITS") ? 2 : ascii_iequals(kw, "DESTROY_ALL_STRUCTURES") ? 3
                             : ascii_iequals(kw, "DESTROY_ALL_INDIGENOUS_SPAWNERS")                                                 ? 4
                                                                                                                             : 0;
        if (mode == 4) {
            const std::string_view type = param(d, 2);
            for (const objects::ObjectHandle h : all)
                if (st->alive(h) && st->has_behavior(h, kSpawner) && (type.empty() || ascii_iequals(type_name_of(*types_, st->type(h)), type)))
                    return false;
            return true;
        }
        const std::string_view faction = param(d, 0);
        const int32_t player = faction.empty() ? -1 : sim_->player_of_faction(std::string(faction));
        if (player < 0 || mode == 0) return false;
        if (mode == 1 || mode == 2) return no_selectable(player, mode == 2);
        uint32_t count = 0;
        bool dying = false;
        for (const objects::ObjectHandle h : all)
            if (st->exists(h) && st->owner(h) == player && st->has_behavior(h, kBaseComponent)) {
                ++count;
                dying = !st->alive(h);
            }
        return count == 0 || (count == 1 && dying);
    });
    collect_set(s, s.number, "poll");
    // Wave 2b: STORY_FOG_POSITION_REVEAL / STORY_FOG_OBJECT_REVEAL through the fog hooks (legacy docs/re/FOG_OF_WAR.md §6.6).
    if (tac.fog_point_visible) {
        s.model.poll("STORY_FOG_POSITION_REVEAL", [&](const lua::StoryEventDef& d) {
            double v[3] = {0.0, 0.0, 0.0};
            std::string_view rest = param(d, 0);
            for (int k = 0; k < 3 && !rest.empty(); ++k) {
                while (!rest.empty() && (rest.front() == ',' || rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
                size_t n = 0;
                while (n < rest.size() && rest[n] != ',' && rest[n] != ' ' && rest[n] != '\t') ++n;
                v[k] = std::atof(std::string(rest.substr(0, n)).c_str());
                rest.remove_prefix(n);
            }
            return tac.fog_point_visible(local, v[0], v[1], v[2]);
        });
        collect_set(s, s.number, "poll");
    }
    if (tac.fog_object_visible) {
        s.model.poll("STORY_FOG_OBJECT_REVEAL", [&](const lua::StoryEventDef& d) {
            const std::string_view type = param(d, 0);
            for (const objects::ObjectHandle h : all)
                if (st->alive(h) && ascii_iequals(type_name_of(*types_, st->type(h)), type) && tac.fog_object_visible(local, st->id(h)))
                    return true;
            return false;
        });
        collect_set(s, s.number, "poll");
    }
}

// ------------------------------------------------------------------------------------ N1 save / load
// (owner: n1-host) SimHost chunks "story", "story.lua", "story.bridge", "story.players" (story_session.hpp).
namespace {

// 2 (stage 2): + the attached tactical story; 3: + the holocron list (GALACTIC_DIALOGS §2.8). Only the current version
// loads (docs/DECISIONS.md "Save versions: only the current one until 1.0").
constexpr uint32_t kStorySaveVersion = 11;  // 11 (#1214): the tactical set's sandbox plot name after the sandbox spawner
// objectives; 10 (#330): a trigger with no galactic event writes kNoEventKind, not
// GalacticEventKind::Count (a version 9 save holds the Count of its day, the value of SpecialPresented now); 9: the tactical story's sandbox spawner objectives after its bridge; 8 (mcx6 review): each definition edit's tactical flag, the RANDOM_STORY stream after the edits; 7: the battle snapshot without its CategoryMask list / base flag, + the orbit record's Ship_Class lists after the STY1 block; 6 (mcx6): + the definition edits after the clock, the mcx6 story gates at the end of the STY1 block; 5: + the DISABLE_RETREAT switches at the end of the STY1 block; 4 (STY1 lane B): + the story rule gates / tutorial state / reinforcement switches
// "story.lua" (write_scripts): 1 galactic sets, 2 + the tactical set, 3 = 2 (it followed kStorySaveVersion), 4:
// each script's Lua state is a script block (alamo/lua/script_save.hpp, legacy docs/re/LUA_SAVE.md §2) instead of a bare
// LuaVm image. Only the current version loads.
constexpr uint32_t kStoryScriptsVersion = 4;
// limit: guard save decode: counts, refuses
constexpr uint32_t kMaxSaveCount = 1u << 24;

uint32_t read_count(ByteReader& r) {
    const uint32_t n = r.u32();
    if (n > kMaxSaveCount) r.fail();
    return r.ok() ? n : 0;
}

void write_strings(ByteWriter& w, const std::vector<std::string>& v) {
    w.u32(static_cast<uint32_t>(v.size()));
    for (const std::string& s : v) w.str(s);
}

bool read_strings(ByteReader& r, std::vector<std::string>& v) {
    const uint32_t n = read_count(r);
    v.clear();
    for (uint32_t i = 0; i < n && r.ok(); ++i) v.push_back(r.str());
    return r.ok();
}

// A trigger's "no galactic event" (GalacticEventKind::Count in memory) on disk, fixed so new kinds do not move it.
constexpr uint32_t kNoEventKind = 0xFFFFFFFFu;

void write_event(ByteWriter& w, const galactic::GalacticEvent& e) {
    const uint32_t kind = e.kind == galactic::GalacticEventKind::Count ? kNoEventKind : static_cast<uint32_t>(e.kind);
    w.i32(e.frame).u32(kind).i32(e.player).i32(e.other_player);
    w.u32(static_cast<uint32_t>(e.planet)).u32(static_cast<uint32_t>(e.other_planet)).u32(e.fleet).u32(e.type);
    w.i32(e.object).i32(e.value);
}

bool read_event(ByteReader& r, galactic::GalacticEvent& e) {
    e.frame = r.i32();
    uint32_t kind = r.u32();
    if (kind == kNoEventKind)
        kind = static_cast<uint32_t>(galactic::GalacticEventKind::Count);
    else if (kind >= static_cast<uint32_t>(galactic::GalacticEventKind::Count))
        r.fail();
    e.kind = static_cast<galactic::GalacticEventKind>(kind);
    e.player = r.i32();
    e.other_player = r.i32();
    e.planet = static_cast<PlanetIndex>(r.u32());
    e.other_planet = static_cast<PlanetIndex>(r.u32());
    e.fleet = r.u32();
    e.type = objects::read_type_index(r);  // #144: through the active remap
    e.object = r.i32();
    e.value = r.i32();
    return r.ok();
}

void write_trigger(ByteWriter& w, const StoryTrigger& t) {
    w.u64(t.frame).u32(t.index).str(t.kind);
    write_event(w, t.event);
    w.str(t.planet).str(t.other_planet).str(t.type).str(t.faction).str(t.other_faction);
    write_strings(w, t.units);
}

bool read_trigger(ByteReader& r, StoryTrigger& t) {
    t.frame = r.u64();
    t.index = r.u32();
    t.kind = r.str();
    if (!read_event(r, t.event)) return false;
    t.planet = r.str();
    t.other_planet = r.str();
    t.type = r.str();
    t.faction = r.str();
    t.other_faction = r.str();
    return read_strings(r, t.units);
}

void write_triggers(ByteWriter& w, const std::vector<StoryTrigger>& v) {
    w.u32(static_cast<uint32_t>(v.size()));
    for (const StoryTrigger& t : v) write_trigger(w, t);
}

bool read_triggers(ByteReader& r, std::vector<StoryTrigger>& v) {
    const uint32_t n = read_count(r);
    v.clear();
    v.reserve(n);
    for (uint32_t i = 0; i < n && r.ok(); ++i) {
        StoryTrigger t;
        if (!read_trigger(r, t)) return false;
        v.push_back(std::move(t));
    }
    return r.ok();
}

}  // namespace

std::string StorySession::save_blocker() const {
    return {};  // stage 2: the attached tactical story saves too
}

void StorySession::write(ByteWriter& w) const {
    w.u32(kStorySaveVersion);
    w.u64(frame_).f64(seconds_);
    // mcx6: the RANDOM_STORY counter, the plot definition edits (each with its tactical flag), then the RANDOM_STORY
    // stream, applied by read() once the save passed its checks.
    {
        save_io::Out a(w);
        a(random_story_count_);
        a.seq(def_edits_, kEditFields);
    }
    random_story_rng_.write(w);
    // Plot sets: identity (checked on read), poll state, fired-log cursor, the StoryModel.
    w.u32(static_cast<uint32_t>(sets_.size()));
    for (const auto& sp : sets_) write_plot_set(w, *sp);
    write_triggers(w, triggers_);
    write_triggers(w, pending_host_);
    write_triggers(w, pending_ui_);
    w.u32(static_cast<uint32_t>(destroyed_seen_.size()));
    for (const uint8_t d : destroyed_seen_) w.u8(d);
    w.boolean(destroyed_init_);
    w.u32(static_cast<uint32_t>(owner_seen_.size()));
    for (const int32_t o : owner_seen_) w.i32(o);
    w.boolean(battle_ != nullptr);
    if (battle_) {
        const Battle& b = *battle_;
        w.u32(static_cast<uint32_t>(b.planet)).i32(b.kind).i32(b.attacker).i32(b.defender);
        w.u32(static_cast<uint32_t>(b.names.size()));
        for (const auto& [owner, name] : b.names) w.i32(owner).str(name);
    }
    w.u32(static_cast<uint32_t>(linked_.size()));
    for (const StoryLinkedTactical& l : linked_) {
        w.u64(l.frame).i32(l.plot_set);
        write_strings(w, l.params);
        w.boolean(l.used);
    }
    w.i32(corruption_player_).i32(corruption_type_);
    w.str(tactical_map_[0]).str(tactical_map_[1]);
    w.boolean(autoresolve_disabled_);
    w.u32(static_cast<uint32_t>(autoresolve_planets_.size()));
    for (const PlanetIndex p : autoresolve_planets_) w.u32(static_cast<uint32_t>(p));
    // The run's logs (log_text / log / lua_messages continue across the load).
    write_strings(w, tactical_headers_);
    w.u32(static_cast<uint32_t>(log_.size()));
    for (const StoryLogEntry& e : log_) {
        w.u64(e.frame).u32(e.sequence).u32(e.plot_set);
        w.str(e.plot).str(e.event).str(e.type).str(e.params).str(e.reward).str(e.via);
    }
    write_strings(w, lines_);
    write_strings(w, lua_messages_);
    // v3: the holocron list; a record names its event's plot set by number (galactic sets, then the tactical one).
    w.boolean(holocron() != nullptr);
    if (const lua::StoryHolocron* h = holocron())
        put_section(w, [this, h](ByteWriter& sub) {
            h->write(sub, [this](const lua::StoryModel* m) -> int32_t {
                for (const auto& sp : sets_)
                    if (&sp->model == m) return static_cast<int32_t>(sp->number);
                if (tactical_ && tactical_->set && &tactical_->set->model == m) return static_cast<int32_t>(tactical_->set->number);
                return -1;
            });
        });
    write_sty1(w);  // v4: the story rule gates / tutorial state / reinforcement switches (STY1 lane B)
    // v7: the orbit record (record_battle_composition), local list then the other list.
    for (const std::vector<int32_t>* v : {&comp_local_, &comp_other_}) {
        w.u32(static_cast<uint32_t>(v->size()));
        for (const int32_t c : *v) w.i32(c);
    }
    // v2: the attached tactical story.
    w.boolean(tactical_ != nullptr);
    if (!tactical_) return;
    const Tactical& t = *tactical_;
    w.u64(t.start_frame).f64(t.spf);
    w.boolean(t.set != nullptr);
    if (t.set) write_plot_set(w, *t.set);
    w.u32(static_cast<uint32_t>(t.pending.size()));
    for (const Tactical::Pending& p : t.pending) {
        write_trigger(w, p.trigger);
        w.u8(static_cast<uint8_t>(p.kind)).i32(p.owner).str(p.target).f64(p.distance);
        write_strings(w, p.heroes);
        w.boolean(p.has_position).f64(p.x).f64(p.y).f64(p.z);
    }
    w.boolean(t.own_bridge != nullptr);
    if (t.own_bridge) put_section(w, [&t](ByteWriter& sub) { write_system(*t.own_bridge, sub); });
    // v9: the sandbox spawner objectives.
    w.boolean(t.sandbox).boolean(t.sandbox_built).i32(t.sandbox_player).u32(static_cast<uint32_t>(t.sandbox_types.size()));
    for (size_t i = 0; i < t.sandbox_types.size(); ++i)
        w.u32(static_cast<uint32_t>(t.sandbox_types[i])).u8(i < t.sandbox_paid.size() ? t.sandbox_paid[i] : uint8_t{0});
    w.str(t.set ? t.set->sandbox_plot : std::string());  // v11 (#1214): the tactical set's sandbox plot
}

bool StorySession::read(ByteReader& r) {
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("story (StorySession)", version, {kStorySaveVersion})) return false;
    const uint64_t frame = r.u64();
    const double seconds = r.f64();
    // The definition edits, applied below once every check passed (they add plots: counts).
    const uint32_t random_story_count = r.u32();
    std::vector<DefinitionEdit> def_edits;
    {
        save_io::In a(r);
        a.seq(def_edits, kEditFields);
    }
    for (const DefinitionEdit& e : def_edits)
        if (e.kind > 1) r.fail();
    SimRng random_story_rng;
    if (!random_story_rng.read(r) || !r.ok()) return false;
    // The edits to undo and to apply: the session's current ones are replaced by the save's. Galactic and tactical edits
    // change different plot sets, so each group keeps its own order. Tactical ones apply only to an attached tactical set
    // (pass 2 of a battle load; pass 1 keeps them for it).
    std::vector<size_t> cur_g, cur_t, sav_g, sav_t;
    for (size_t i = 0; i < def_edits_.size(); ++i) (def_edits_[i].tactical ? cur_t : cur_g).push_back(i);
    for (size_t i = 0; i < def_edits.size(); ++i) (def_edits[i].tactical ? sav_t : sav_g).push_back(i);
    const bool tac_attached = tactical_ && tactical_->set;
    const size_t applied_t = tac_attached ? std::min(tactical_applied_, cur_t.size()) : 0;
    size_t keep_g = 0, keep_t = 0;  // common prefixes (already applied, kept)
    while (keep_g < cur_g.size() && keep_g < sav_g.size() && def_edits_[cur_g[keep_g]] == def_edits[sav_g[keep_g]]) ++keep_g;
    while (keep_t < applied_t && keep_t < sav_t.size() && def_edits_[cur_t[keep_t]] == def_edits[sav_t[keep_t]]) ++keep_t;
    std::vector<std::pair<uint32_t, int64_t>> plot_delta;  // plot set number -> plots added (set order of first use)
    auto add_delta = [&plot_delta](uint32_t set, int64_t d) {
        for (auto& [num, v] : plot_delta)
            if (num == set) {
                v += d;
                return;
            }
        plot_delta.emplace_back(set, d);
    };
    auto delta_of = [&plot_delta](uint32_t set) {
        for (const auto& [num, v] : plot_delta)
            if (num == set) return v;
        return int64_t{0};
    };
    for (size_t i = keep_g; i < cur_g.size(); ++i)
        if (def_edits_[cur_g[i]].kind == 0) add_delta(def_edits_[cur_g[i]].set, -1);
    for (size_t i = keep_g; i < sav_g.size(); ++i) {
        const DefinitionEdit& e = def_edits[sav_g[i]];
        if (e.kind != 0) continue;
        bool known = false;
        for (const auto& sp : sets_) known = known || sp->number == e.set;
        if (!known) return false;  // a RANDOM_STORY plot of a set this session does not have
        add_delta(e.set, 1);
    }
    int64_t tac_delta = 0;
    if (tac_attached) {
        for (size_t i = keep_t; i < applied_t; ++i) tac_delta -= def_edits_[cur_t[i]].kind == 0 ? 1 : 0;
        for (size_t i = keep_t; i < sav_t.size(); ++i) {
            if (def_edits[sav_t[i]].set != tactical_->set->number) return false;
            tac_delta += def_edits[sav_t[i]].kind == 0 ? 1 : 0;
        }
    }
    const uint32_t nsets = read_count(r);
    if (!r.ok() || nsets != sets_.size()) return false;
    std::vector<SetIn> sets(nsets);
    for (uint32_t i = 0; i < nsets; ++i) {
        const Set& s = *sets_[i];
        SetIn& in = sets[i];
        if (!read_plot_set(r, in) || in.player != s.player || in.number != s.number || in.file != s.file ||
            static_cast<int64_t>(in.plot_count) != static_cast<int64_t>(s.model.plot_count()) + delta_of(s.number) ||
            in.script_count != s.scripts.size())
            return false;
    }
    std::vector<StoryTrigger> triggers, pending_host, pending_ui;
    if (!read_triggers(r, triggers) || !read_triggers(r, pending_host) || !read_triggers(r, pending_ui)) return false;
    std::vector<uint8_t> destroyed_seen(read_count(r));
    for (uint8_t& d : destroyed_seen) d = r.u8();
    const bool destroyed_init = r.boolean();
    std::vector<int32_t> owner_seen(read_count(r));
    for (int32_t& o : owner_seen) o = r.i32();
    std::unique_ptr<Battle> battle;
    if (r.boolean()) {
        battle = std::make_unique<Battle>();
        battle->planet = static_cast<PlanetIndex>(r.u32());
        battle->kind = r.i32();
        battle->attacker = r.i32();
        battle->defender = r.i32();
        const uint32_t nn = read_count(r);
        for (uint32_t i = 0; i < nn && r.ok(); ++i) {
            const int32_t owner = r.i32();
            battle->names.emplace_back(owner, r.str());
        }
    }
    std::vector<StoryLinkedTactical> linked(read_count(r));
    for (StoryLinkedTactical& l : linked) {
        l.frame = r.u64();
        l.plot_set = r.i32();
        if (!read_strings(r, l.params)) return false;
        l.used = r.boolean();
    }
    const int32_t corruption_player = r.i32(), corruption_type = r.i32();
    std::string tactical_map0 = r.str(), tactical_map1 = r.str();
    const bool autoresolve_disabled = r.boolean();
    std::vector<PlanetIndex> autoresolve_planets(read_count(r));
    for (PlanetIndex& p : autoresolve_planets) p = static_cast<PlanetIndex>(r.u32());
    std::vector<std::string> tactical_headers, lines, lua_messages;
    if (!read_strings(r, tactical_headers)) return false;
    std::vector<StoryLogEntry> log(read_count(r));
    for (StoryLogEntry& e : log) {
        e.frame = r.u64();
        e.sequence = r.u32();
        e.plot_set = r.u32();
        e.plot = r.str();
        e.event = r.str();
        e.type = r.str();
        e.params = r.str();
        e.reward = r.str();
        e.via = r.str();
    }
    if (!read_strings(r, lines) || !read_strings(r, lua_messages) || !r.ok()) return false;
    const bool has_holocron = r.boolean();
    std::span<const uint8_t> holocron_bytes;
    if (has_holocron) holocron_bytes = r.raw(r.u32());
    if (!r.ok()) return false;
    Sty1Save sty1;
    if (!read_sty1(r, sty1)) return false;
    std::vector<int32_t> comp[2];  // the orbit record
    for (std::vector<int32_t>& v : comp) {
        v.resize(read_count(r));
        for (int32_t& c : v) c = r.i32();
    }
    // The attached tactical story (stage 2; see the header for the two load passes).
    bool has_set = false, has_own = false;
    uint64_t tac_start = 0;
    double tac_spf = 0.0;
    TacticalResume tac_id;
    SetIn tac_set;
    std::span<const uint8_t> own_bridge;
    std::vector<Tactical::Pending> pending;
    const bool has_tac = r.boolean();
    if (has_tac) {
        tac_start = r.u64();
        tac_spf = r.f64();
        has_set = r.boolean();
        if (has_set) {
            tac_id.has_set = true;
            if (!read_plot_set(r, tac_set)) return false;
            tac_id.player = tac_set.player;
            tac_id.number = tac_set.number;
            tac_id.file = tac_set.file;
            if (tactical_) {  // pass 2: the rebuilt battle's tactical set must be the saved one
                const Set* s = tactical_->set.get();
                if (!s || s->player != tac_id.player || s->number != tac_id.number || s->file != tac_id.file ||
                    static_cast<int64_t>(tac_set.plot_count) != static_cast<int64_t>(s->model.plot_count()) + tac_delta ||
                    tac_set.script_count != s->scripts.size())
                    return false;
            }
        }
        pending.resize(read_count(r));
        for (Tactical::Pending& p : pending) {
            if (!read_trigger(r, p.trigger)) return false;
            const uint8_t kind = r.u8();
            if (kind > static_cast<uint8_t>(TacticalStoryEvent::Count)) r.fail();
            p.kind = static_cast<TacticalStoryEvent>(kind);
            p.owner = r.i32();
            p.target = r.str();
            p.distance = r.f64();
            if (!read_strings(r, p.heroes)) return false;
            p.has_position = r.boolean();
            p.x = r.f64();
            p.y = r.f64();
            p.z = r.f64();
        }
        has_own = r.boolean();
        if (has_own) own_bridge = r.raw(r.u32());
        // mcx4 t09: the sandbox spawner objectives
        tac_id.sandbox = r.boolean();
        tac_id.sandbox_built = r.boolean();
        tac_id.sandbox_player = r.i32();
        const uint32_t n = read_count(r);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            tac_id.sandbox_types.push_back(objects::read_type_index(r));  // #144: through the active remap
            tac_id.sandbox_paid.push_back(r.u8());
        }
        tac_id.sandbox_plot = r.str();  // v11 (#1214)
    }
    if (!r.ok() || !r.done()) return false;
    if (tactical_ && (!has_tac || has_set != (tactical_->set != nullptr) || has_own != (tactical_->own_bridge != nullptr)))
        return false;  // a battle the save does not have, or another tactical story
    if (tactical_ && tactical_->set && tactical_->set->sandbox_plot != tac_id.sandbox_plot) return false;  // pass 2 (#1214)
    // every check passed - the session's definition edits become the save's (the differing ones undone newest first,
    // then the save's applied in order), before the models read their state.
    {
        std::vector<std::vector<EditChange>> undo(def_edits.size());
        if (tac_attached)
            for (size_t i = applied_t; i-- > keep_t;) undo_definition_edit(def_edits_[cur_t[i]], def_undo_[cur_t[i]]);
        for (size_t i = cur_g.size(); i-- > keep_g;) undo_definition_edit(def_edits_[cur_g[i]], def_undo_[cur_g[i]]);
        for (size_t i = 0; i < keep_g; ++i) undo[sav_g[i]] = std::move(def_undo_[cur_g[i]]);
        for (size_t i = 0; i < keep_t; ++i) undo[sav_t[i]] = std::move(def_undo_[cur_t[i]]);
        bool ok = true;
        for (size_t i = keep_g; i < sav_g.size() && ok; ++i) ok = apply_definition_edit(def_edits[sav_g[i]], &undo[sav_g[i]]);
        if (tac_attached)
            for (size_t i = keep_t; i < sav_t.size() && ok; ++i) ok = apply_definition_edit(def_edits[sav_t[i]], &undo[sav_t[i]]);
        def_edits_ = std::move(def_edits);
        def_undo_ = std::move(undo);
        tactical_applied_ = tac_attached ? sav_t.size() : 0;
        random_story_count_ = random_story_count;
        random_story_rng_ = random_story_rng;
        if (!ok) return false;  // the save was written by this build: an edit that does not apply again is corrupt data
    }
    // The models last (each StoryModel::read is all-or-nothing; a later model refusing its data leaves the earlier ones
    // loaded - SimHost::load then fails and the session is discarded).
    for (uint32_t i = 0; i < nsets; ++i) {
        Set& s = *sets_[i];
        ByteReader mr(sets[i].model);
        if (!s.model.read(mr) || !mr.ok() || !mr.done()) return false;
        if (sets[i].fired_seen > s.model.fired().size()) return false;
    }
    if (tactical_ && has_set) {
        Set& s = *tactical_->set;
        ByteReader mr(tac_set.model);
        if (!s.model.read(mr) || !mr.ok() || !mr.done() || tac_set.fired_seen > s.model.fired().size()) return false;
    }
    // The holocron after the models, then its references re-linked to the loaded plot sets (the
    // tactical one only in pass 2, when the battle is rebuilt).
    lua::StoryHolocron* holo = !sets_.empty() ? &sets_.front()->model.holocron()
                               : tactical_ && tactical_->set ? &tactical_->set->model.holocron() : nullptr;
    if (holo && has_holocron) {
        ByteReader hr(holocron_bytes);
        if (!holo->read(hr) || !hr.ok() || !hr.done()) return false;
        for (const auto& sp : sets_) holo->relink(static_cast<int32_t>(sp->number), &sp->model);
        if (tactical_ && tactical_->set) holo->relink(static_cast<int32_t>(tactical_->set->number), &tactical_->set->model);
    } else if (holo) {
        holo->clear();
    }
    if (tactical_ && has_own) {  // read in place: the tactical VMs hold this bridge
        ByteReader br(own_bridge);
        if (!read_system(*tactical_->own_bridge, br) || !br.done()) return false;
    }
    if (tactical_) {
        tactical_->start_frame = tac_start;
        tactical_->spf = tac_spf;
        tactical_->pending = std::move(pending);
        tactical_->sandbox = tac_id.sandbox;  // mcx4 t09
        tactical_->sandbox_built = tac_id.sandbox_built;
        tactical_->sandbox_player = tac_id.sandbox_player;
        tactical_->sandbox_types.assign(tac_id.sandbox_types.begin(), tac_id.sandbox_types.end());
        tactical_->sandbox_paid = tac_id.sandbox_paid;
        if (Set* s = tactical_->set.get()) {
            s->credits_seen = tac_set.credits_seen;
            s->last_credits = tac_set.last_credits;
            s->fired_seen = static_cast<size_t>(tac_set.fired_seen);
            s->model.script_errors().clear();
        }
        resume_tactical_.reset();
    } else if (has_tac) {  // pass 1: the battle host's rebuild resumes this battle (begin_battle)
        resume_tactical_ = std::make_unique<TacticalResume>(std::move(tac_id));
    } else {
        resume_tactical_.reset();
    }
    for (uint32_t i = 0; i < nsets; ++i) {
        Set& s = *sets_[i];
        s.credits_seen = sets[i].credits_seen;
        s.last_credits = sets[i].last_credits;
        s.fired_seen = static_cast<size_t>(sets[i].fired_seen);
        s.model.script_errors().clear();
    }
    frame_ = frame;
    seconds_ = seconds;
    triggers_ = std::move(triggers);
    pending_host_ = std::move(pending_host);
    pending_ui_ = std::move(pending_ui);
    destroyed_seen_ = std::move(destroyed_seen);
    destroyed_init_ = destroyed_init;
    owner_seen_ = std::move(owner_seen);
    battle_ = std::move(battle);
    linked_ = std::move(linked);
    corruption_player_ = corruption_player;
    corruption_type_ = corruption_type;
    tactical_map_[0] = std::move(tactical_map0);
    tactical_map_[1] = std::move(tactical_map1);
    autoresolve_disabled_ = autoresolve_disabled;
    autoresolve_planets_ = std::move(autoresolve_planets);
    comp_local_ = std::move(comp[0]);  // mcx6 t03
    comp_other_ = std::move(comp[1]);
    gates_ = std::move(sty1.gates);  // STY1 lane B
    tutorial_ = std::move(sty1.tutorial);
    reinforce_off_ = std::move(sty1.reinforce_off);
    retreat_off_ = std::move(sty1.retreat_off);
    load_campaign_.reset();
    sync_gates();
    tactical_headers_ = std::move(tactical_headers);
    log_ = std::move(log);
    lines_ = std::move(lines);
    lua_messages_ = std::move(lua_messages);
    return true;
}

void StorySession::write_scripts(ByteWriter& w) const {
    auto write_set = [&w](const Set& s) {
        w.u32(static_cast<uint32_t>(s.scripts.size()));
        for (const Script& sc : s.scripts) {
            w.u32(sc.plot).str(sc.name).f64(sc.rate).f64(sc.last_service).boolean(sc.serviced);
            w.u64(static_cast<uint64_t>(sc.errors_seen));
            put_section(w, [&sc](ByteWriter& sub) { lua::write_script_block(sub, *sc.vm); });
        }
    };
    w.u32(kStoryScriptsVersion);
    w.u32(static_cast<uint32_t>(sets_.size()));
    for (const auto& sp : sets_) write_set(*sp);
    const Set* tac = tactical_ ? tactical_->set.get() : nullptr;  // the tactical set's scripts
    w.boolean(tac != nullptr);
    if (tac) write_set(*tac);
}

bool StorySession::read_scripts(ByteReader& r) {
    struct ScriptIn {
        uint32_t plot = 0;
        std::string name;
        double rate = 0.0, last_service = 0.0;
        bool serviced = false;
        uint64_t errors_seen = 0;
        std::span<const uint8_t> vm;
    };
    auto parse_set = [&r](std::vector<ScriptIn>& out) {
        out.resize(read_count(r));
        for (ScriptIn& si : out) {
            si.plot = r.u32();
            si.name = r.str();
            si.rate = r.f64();
            si.last_service = r.f64();
            si.serviced = r.boolean();
            si.errors_seen = r.u64();
            si.vm = r.raw(r.u32());
        }
        return r.ok();
    };
    auto matches = [](const Set& s, const std::vector<ScriptIn>& in) {
        if (in.size() != s.scripts.size()) return false;
        for (size_t k = 0; k < in.size(); ++k)
            if (in[k].plot != s.scripts[k].plot || in[k].name != s.scripts[k].name) return false;
        return true;
    };
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("story.lua (StorySession scripts)", version, {kStoryScriptsVersion})) return false;
    const uint32_t nsets = read_count(r);
    if (!r.ok() || nsets != sets_.size()) return false;
    std::vector<Set*> targets;
    std::vector<std::vector<ScriptIn>> in(nsets);
    for (uint32_t i = 0; i < nsets; ++i) {
        if (!parse_set(in[i]) || !matches(*sets_[i], in[i])) return false;
        targets.push_back(sets_[i].get());
    }
    const bool has_tac = r.boolean();
    if (has_tac) {
        std::vector<ScriptIn> tac;
        if (!parse_set(tac)) return false;
        if (tactical_) {  // pass 2 (without an attached tactical story: pass 1, the tactical scripts wait for pass 2)
            if (!tactical_->set || !matches(*tactical_->set, tac)) return false;
            in.push_back(std::move(tac));
            targets.push_back(tactical_->set.get());
        }
    }
    if (!r.ok() || !r.done()) return false;
    if (tactical_ && tactical_->set && !has_tac) return false;  // a tactical story the save does not have
    // Each read is all-or-nothing (see read() for a later refusal). The script block (legacy docs/re/LUA_SAVE.md §2 / §4): it names
    // the script and its thread records; the session's rebuilt VM (a galactic set's: Base_Definitions and main already
    // ran at start()) is replaced whole, keeping only its host attachments (ScriptLoad::Any); a resumed battle's tactical
    // VM was made by name and ran nothing (#954), so it must still be the from-save instance (ScriptLoad::FromSave).
    for (size_t i = 0; i < in.size(); ++i)
        for (size_t k = 0; k < in[i].size(); ++k) {
            ByteReader vr(in[i][k].vm);
            const Script& target = targets[i]->scripts[k];
            lua::LuaVm& vm = *target.vm;
            const lua::ScriptLoad mode = target.from_save ? lua::ScriptLoad::FromSave : lua::ScriptLoad::Any;
            std::string err;
            const bool ok = lua::read_script_block(vr, vm, mode, &err);
            if (!ok || !vr.ok() || !vr.done()) {
                if (!err.empty()) log::write(log::Level::Warn, "story", "cannot load script '" + in[i][k].name + "': " + err);
                return false;
            }
        }
    for (size_t i = 0; i < in.size(); ++i)
        for (size_t k = 0; k < in[i].size(); ++k) {
            Script& sc = targets[i]->scripts[k];
            sc.from_save = false;  // filled
            sc.rate = in[i][k].rate;
            sc.last_service = in[i][k].last_service;
            sc.serviced = in[i][k].serviced;
            // Lua errors are diagnostics: only the ones the loaded VM still lists count as seen.
            sc.errors_seen = std::min(static_cast<size_t>(in[i][k].errors_seen), sc.vm->errors().size());
        }
    return true;
}

// The shared families: through their own write / read (save_session.hpp write_system / read_system).
void StorySession::write_bridge(ByteWriter& w) const { write_system(lua_->bridge, w); }
bool StorySession::read_bridge(ByteReader& r) { return read_system(lua_->bridge, r); }

void StorySession::write_players(ByteWriter& w) const {
#if defined(ALAMO_LUA_PLAYERS)
    write_system(lua_->players, w);
#else
    (void)w;  // no players family: nothing to save
#endif
}

bool StorySession::read_players(ByteReader& r) {
#if defined(ALAMO_LUA_PLAYERS)
    return read_system(lua_->players, r);
#else
    return r.done();
#endif
}

void StorySession::write_presentation(ByteWriter& w) const { write_system(lua_->presentation, w); }  // N1 stage 2
bool StorySession::read_presentation(ByteReader& r) { return read_system(lua_->presentation, r); }

}  // namespace alamo::sim
