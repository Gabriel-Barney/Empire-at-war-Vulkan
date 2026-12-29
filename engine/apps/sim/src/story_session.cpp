#include "story_session_impl.hpp"

#include <algorithm>
#include <iterator>

#include "alamo/galactic/conflicts.hpp"
#include "alamo/lua/gc_schedule.hpp"  // OPT2 t04
#include "alamo/lua/script_remaining.hpp"  // Int-final: attach_global_values
#include "alamo/lua/story_events.hpp"

#include <lua.h>

namespace alamo::sim {

namespace {

// Whether a galactic stream event reaches the story. Not: a TSW planet destruction (value 1: battle plots only, §7),
// and #330's SpecialPresented (presentation only, no story event).
bool story_visible(const galactic::GalacticEvent& e) {
    if (e.kind == galactic::GalacticEventKind::PlanetDestroyed && e.value == 1) return false;
    return e.kind != galactic::GalacticEventKind::SpecialPresented && e.kind != galactic::GalacticEventKind::LandInvade;  // #999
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

// The galactic rules' type index `ty` names the same type in the object type database (they share one
// index space when the rules were extracted from it; hand-made test rules may not).
bool same_type(const objects::GameObjectTypes& types, const galactic::GalacticRules& rules, uint32_t ty) {
    return ty < rules.types.size() && ty < types.raw().type_count() && ascii_iequals(types.name(ty), rules.types[ty].name);
}

}  // namespace

// --------------------------------------------------------------------------------------------- session
StorySession::StorySession(galactic::GalacticSim& sim, objects::ObjectStore& store, const objects::GameObjectTypes& types,
                           GameRandom& rng)
    : sim_(&sim), store_(&store), types_(&types), rng_(&rng), lua_(std::make_unique<Families>()) {
    // mcx4 t07 (MCX4_RE_ANSWERS_GALACTIC Q7.6): the global lock +0x41 starts as the campaign's Is_Autoresolve_Allowed false
    // (0x28dbe0 at L14); DISABLE / ENABLE_AUTORESOLVE rewrite it later. A loaded story save restores its own value.
    autoresolve_disabled_ = sim.campaign_autoresolve_disabled();
    lua_->players.attach_galactic(sim_);
    lua::LuaPlayerWorld* world = &lua_->players;
    lua_->bridge.is_enemy = [world](int32_t a, int32_t b) {
        return world->valid(a) && world->valid(b) && world->relation(a, b) == lua::PlayerRelation::Enemy;
    };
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
// The story event of a UI notification that carries a name; nullptr for SelectUnit, which carries an object.
static const lua::StoryEventType<lua::StoryName>* ui_name_event(StoryUiEvent e) {
    using namespace lua::story_type;
    switch (e) {
        case StoryUiEvent::SelectPlanet: return &kSelectPlanet;
        case StoryUiEvent::ZoomIntoPlanet: return &kZoomIntoPlanet;
        case StoryUiEvent::ZoomOutPlanet: return &kZoomOutPlanet;
        case StoryUiEvent::ClickGui: return &kClickGui;
        case StoryUiEvent::SpeechDone: return &kSpeechDone;
        case StoryUiEvent::MovieDone: return &kMovieDone;
        case StoryUiEvent::Generic: return &kGeneric;
        case StoryUiEvent::MissionLost: return &kMissionLost;
        case StoryUiEvent::BuyBlackMarket: return &kBuyBlackMarket;
        case StoryUiEvent::GalacticSabotage: return &kGalacticSabotage;
        case StoryUiEvent::OpenCorruption: return &kOpenCorruption;
        case StoryUiEvent::SelectUnit:
        case StoryUiEvent::Count: break;
    }
    return nullptr;
}
std::string_view story_ui_event_type(StoryUiEvent e) {
    if (e == StoryUiEvent::SelectUnit) return "STORY_SELECT_UNIT";
    const lua::StoryEventType<lua::StoryName>* type = ui_name_event(e);
    return type ? type->name : std::string_view();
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
        // the local player's own actions, heard by every plot of the set (0x32e5f0 [H])
        const bool attached = tactical_ && tactical_->set && (n.player < 0 || n.player == tactical_player());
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
const lua::PresentationLog* StorySession::presentation() const { return &lua_->presentation; }
lua::ObjectBridge* StorySession::object_bridge() { return &lua_->bridge; }
lua::StoryTable* StorySession::galactic_story_table() { return &lua_->table; }
lua::StoryModel* StorySession::first_story_model() { return sets_.empty() ? nullptr : &sets_.front()->model; }
lua::LuaPlayerWorld* StorySession::player_world() {
    return &lua_->players;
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

bool StorySession::start(const StoryStart& st, std::vector<std::string>* diagnostics) {
    files_ = st.files;
    global_values_ = st.global_values;  // Int-final
    lua_->fallback_values = st.fallback_values;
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
            // #1884: retail logs the file and loads the other sets (0x28dbe0 ignores 0x329aa0's result)
            note("story: " + err);
            continue;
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
        set->model.on_reward = [this, raw](uint32_t plot, uint32_t, const std::string& type,
                                           const std::vector<lua::StoryParam>& params) {
            std::vector<std::string> rp;
            for (size_t i = 0; i < params.size(); ++i) rp.push_back(param_text(params, i));
            apply_reward(*raw, plot, type, rp);
        };
        sets_.push_back(std::move(set));
    }
    if (sets_.empty() && !st.plot_sets.empty()) return false;  // [port] no plot set loaded: reported as a story that did not start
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
            host.fallback_values = st.fallback_values;
            lua::LuaVmOptions opt;
            opt.script_name = script;
            sc.vm = std::make_unique<lua::LuaVm>(host, opt);
            lua::attach_story(*sc.vm, &s.model);
            lua::attach_story_table(*sc.vm, &lua_->table);  // q6 t03
            lua::attach_player_world(*sc.vm, &lua_->players);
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
        if (static_cast<StoryUiEvent>(e.value) != StoryUiEvent::SelectUnit) return out;
        n.name = t.type;
        n.planet = t.planet;
        n.owner = e.other_player;
        n.owner_neutral = e.other_player >= 0 && e.other_player == sim_->neutral_player();
        n.has_object = e.object != 0;
        out.emplace_back("STORY_SELECT_UNIT", n);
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
        // S10 battle results (BattleWon / BattleLost, posted by the conflict manager); routed player-scoped (route()): the
        // winner's / loser's plot sets only [inferred].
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
        default: break;
    }
    return out;
}

std::vector<lua::StoryEvent> StorySession::trigger_events(const StoryTrigger& t) const {
    using K = galactic::GalacticEventKind;
    using namespace lua::story_type;
    const galactic::GalacticEvent& e = t.event;
    if (t.kind.rfind("Ui", 0) == 0) {  // notify_ui
        // The UI notifications pass no player in retail (0x32e5f0 (mgr, type, 0, ...) for SELECT_PLANET 0x1a, ZOOM_INTO / OUT
        // 0x1b / 0x1c, CLICK_GUI 0x1d (0x32e9b0), SPEECH_DONE 0x1e, GENERIC 0x21, SELECT_UNIT 0x24, MISSION_LOST 0x32,
        // BUY_BLACK_MARKET 0x38, GALACTIC_SABOTAGE 0x39, OPEN_CORRUPTION 0x3c [H]) -> every plot set. Thrawn's Revenge hangs
        // its build filter clicks (GCUtilityHandleClicks.xml) on the Independent_Forces plot set, not the human's.
        if (const auto* type = ui_name_event(static_cast<StoryUiEvent>(e.value))) return {{*type, {t.type, t.planet}}};
        return {};
    }
    const std::string planet = planet_type_name(e.planet);
    switch (e.kind) {
        // the timed corruption transition began (retail wrappers 0x3f6810 / 0x3f6770, GRC 4.3)
        case K::CorruptionStarted: return {{kGeneric, {e.value != 0 ? "increase_corruption" : "decrease_corruption", planet}}};
        // #65 t02: Neutralize_Hero's executor 0x616740 raises "hero_neutralized" for any player's neutralize and the siphon
        // entry alike (legacy docs/re/STY1_GENERIC_AUTOSAVE.md §2, legacy docs/re/GALAB_ABILITIES_RE.md §7.6 step 6 [H]). Its
        // LAND_ON / DEPLOY story call comes first (the SpecialApplied the sim emits before this event, #252).
        case K::HeroNeutralized: return {{kGeneric, {"hero_neutralized", planet}}};
        // the structure type's name: the command executor and the SABOTAGE_STRUCTURE reward (L1P4_LUA_GAPS 2.5). BUY_BLACK_MARKET
        // 0x38 is not derived from the executed BlackMarketPurchase: the dialog raises it at click time (L1P4_LUA_GAPS 2.1), so
        // the host sends StoryUiEvent::BuyBlackMarket from its buy handler.
        case K::GalacticSabotage: return {{kGalacticSabotage, {t.type, planet}}};
        case K::BattleRetreat:  // STY1 t03
            return {{kGenericRetreatComplete, {"retreat_complete", planet}, e.player}, {kRetreat, {planet}, e.player}};
        default: return {};
    }
}

void StorySession::raise(const std::vector<lua::StoryEvent>& events, std::string_view via) {
    for (size_t si = 0; si < sets_.size(); ++si)
        for (const lua::StoryEvent& e : events) {
            if (!e.heard_by(sets_[si]->player)) continue;
            sets_[si]->model.dispatch(e);
            collect(si, via);
        }
}

void StorySession::route(const StoryTrigger& t) {
    const std::string via = "trigger:" + t.kind + "#" + std::to_string(t.index);
    raise(trigger_events(t), via);
    const auto list = notifications(t);
    // Player-scoped dispatches (legacy docs/re/STORY.md 1.3: the optional player argument): the S10 battle results go to
    // the winning / losing player's plot sets only.
    using K = galactic::GalacticEventKind;
    const bool scoped = (t.event.kind == K::BattleWon || t.event.kind == K::BattleLost) && t.event.player >= 0;
    for (size_t si = 0; si < sets_.size(); ++si) {
        if (scoped && sets_[si]->player != t.event.player) continue;
        for (const auto& [type, n] : list) {
            sets_[si]->model.dispatch(type, n);
            collect(si, via);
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
            s.model.for_each_plot([&](uint32_t p) {
                for (Script& sc : s.scripts)
                    if (sc.plot == p && galactic_top) service_script(si, sc, frame, mode_seconds);
                s.model.service_plot(p);
                collect(si, "clock");
            });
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

}  // namespace alamo::sim
