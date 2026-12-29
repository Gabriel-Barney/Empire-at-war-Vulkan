#include "story_session_impl.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>

#include "alamo/core/dmath.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/lua/script_remaining.hpp"  // Int-final: attach_global_values
#include "alamo/lua/story_events.hpp"

namespace alamo::sim {

namespace {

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

// The story event of a tactical notification that carries only a name.
const lua::StoryEventType<lua::StoryName>* tactical_name_event(TacticalStoryEvent e) {
    using namespace lua::story_type;
    switch (e) {
        case TacticalStoryEvent::BaseDestroyed: return &kDestroyBase;
        case TacticalStoryEvent::ClickGui: return &kClickGui;
        case TacticalStoryEvent::SpeechDone: return &kSpeechDone;
        case TacticalStoryEvent::Generic: return &kGeneric;
        default: return nullptr;
    }
}

double dist3(Vec3 a, Vec3 b) {
    const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
    const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
    const double dz = static_cast<double>(a.z) - static_cast<double>(b.z);
    return dmath::sqrt(dx * dx + dy * dy + dz * dz);
}

}  // namespace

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

bool StorySession::sweep_fire(size_t set, uint32_t plot, uint32_t event) {
    if (set >= sets_.size()) return false;
    const bool fired = sets_[set]->model.trigger_event(plot, event);
    collect(set, "sweep");
    return fired;
}

uint32_t StorySession::handle_esc() {
    uint32_t calls = 0;
    auto offer = [&](Set& s) {
        s.model.for_each_plot([&](uint32_t p) {
            if (!s.model.plot(p).active) return;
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
        });
    };
    if (tactical_) {
        if (tactical_->set) offer(*tactical_->set);
    } else {
        for (auto& s : sets_) offer(*s);
    }
    return calls;
}
int32_t StorySession::tactical_player() const { return tactical_ && tactical_->set ? tactical_->set->player : -1; }  // S4
std::span<const TacticalPlots> StorySession::tactical_plots() const {
    return tactical_ && tactical_->set ? std::span<const TacticalPlots>(tactical_->set->files) : std::span<const TacticalPlots>();
}
std::string StorySession::tactical_plots_file() const { return tactical_plots().empty() ? std::string() : tactical_plots().back().file; }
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
            note("story: the resumed battle's tactical plots cannot load (no store / file provider)");
            return false;
        }
        if (!load_tactical(res.files, res.player, diagnostics, res.number, true)) return false;  // #954: no script runs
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
    // Trigger line + STORY_SPACE/LAND_TACTICAL to every player's galactic plot set, at once (legacy docs/re/STORY.md 4.1).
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
    const int32_t local = s.local_player >= 0 ? s.local_player : sim_->local_player();
    std::vector<TacticalPlots> plots;
    bool linked = false;  // the plots came from a LINK_TACTICAL reward (the story's linked battle, state 9)
    if (s.request) {
        lua::StoryNotification n;
        n.planet = planet_type_name(b->planet);
        n.location = b->kind;
        // Wave 2b (legacy docs/re/SCRIPT_GAPS.md §4.1): single player only; Param2 planets or no battle planet; Param1 = the plots
        // file for the plot's player. Every active plot gets the event, also those of a player who does not fight, and every
        // file named loads, in the order of the plot table all players share (0x32e5f0, 0x455710 [H]).
        if (!s.multiplayer)
            lua_->table.dispatch(type, n, [&](const lua::StoryTable::PlotRef& r, std::span<const lua::StoryFired> fired) {
                const Set& set = *sets_[r.set];
                for (const lua::StoryFired& f : fired) {
                    if (f.event_type != type) continue;
                    const auto& ep = set.model.plot(f.plot).events[f.event].event_params;
                    const std::string_view file = ep.empty() ? std::string_view() : ascii_trim(ep[0].text);
                    if (!file.empty()) plots.push_back({set.player, std::string(file)});
                }
                collect(r.set, via);
            });
        // A LINK_TACTICAL reward for this planet and kind (Param1 planet, Param2 SPACE / LAND / GROUND, Param7 plots). A
        // battle that is not marked as the story's takes one only when nothing else names plots [port].
        if (s.plots_file.empty() && (s.request->linked || plots.empty()))
            for (StoryLinkedTactical& l : linked_) {
                if (l.used || l.params.size() < 7 || ascii_trim(l.params[6]).empty()) continue;
                const std::string_view where = ascii_trim(l.params[0]), kind = ascii_trim(l.params[1]);
                const bool kind_ok = space ? ascii_iequals(kind, "SPACE") : (ascii_iequals(kind, "LAND") || ascii_iequals(kind, "GROUND"));
                if (!kind_ok || !(ascii_iequals(where, n.planet) || ascii_iequals(where, t.planet))) continue;
                const bool set_known = l.plot_set >= 0 && static_cast<size_t>(l.plot_set) < sets_.size();
                plots.push_back({local >= 0 || !set_known ? local : sets_[static_cast<size_t>(l.plot_set)]->player,
                                 std::string(ascii_trim(l.params[6]))});
                l.used = true;
                linked = true;
                break;
            }
    }
    if (!s.plots_file.empty()) plots.push_back({local, s.plots_file});
    int32_t owner = local;
    if (owner < 0 && !plots.empty()) owner = plots.back().player;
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
        if (!files_) note("story: no file provider for the tactical plots");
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

bool StorySession::load_tactical(const std::vector<TacticalPlots>& files, int32_t player, std::vector<std::string>* diagnostics,
                                 uint32_t number_override, bool from_save) {
    auto set = std::make_unique<Set>();
    set->player = player;
    set->number = number_override != UINT32_MAX ? number_override : static_cast<uint32_t>(sets_.size() + tactical_headers_.size());
    for (const TacticalPlots& f : files) {
        const uint32_t first = static_cast<uint32_t>(set->model.plot_count());
        const size_t warned = set->model.warnings().size();
        std::string err;
        const bool ok = set->model.load_plots(*files_, f.file, &err);
        for (uint32_t p = first; p < set->model.plot_count(); ++p) set->model.plot(p).player = f.player;
        if (diagnostics) {
            for (size_t i = warned; i < set->model.warnings().size(); ++i)
                diagnostics->push_back("story " + f.file + ": " + set->model.warnings()[i]);
            if (!ok) diagnostics->push_back("story: " + err);
        }
        if (ok || set->model.plot_count() > first) set->files.push_back(f);
    }
    if (!files.empty() && set->files.empty()) return false;  // an empty list: a set for the sandbox plot (#1214)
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
    set->model.on_reward = [this, raw](uint32_t plot, uint32_t, const std::string& type, const std::vector<lua::StoryParam>& params) {
        std::vector<std::string> rp;
        for (size_t i = 0; i < params.size(); ++i) rp.push_back(param_text(params, i));
        apply_reward(*raw, plot, type, rp);
    };
    tactical_->set = std::move(set);
    Set& s = *tactical_->set;
    for (uint32_t p = 0; p < s.model.plot_count(); ++p) {
        const std::string& script = s.model.plot(p).lua_script;
        if (script.empty() || !s.model.plot(p).in_table) continue;  // a plot file named twice runs once
        Script sc;
        sc.plot = p;
        sc.name = script;
        lua::LuaHost host;
        host.store = tactical_->store;
        host.types = types_;
        host.rng = rng_;
        host.files = files_;
        host.campaign = true;
        host.fallback_values = lua_->fallback_values;
        lua::LuaVmOptions opt;
        opt.script_name = script;
        sc.vm = std::make_unique<lua::LuaVm>(host, opt);
        lua::attach_story(*sc.vm, &s.model);
        lua::attach_player_world(*sc.vm, &lua_->players);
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
    std::string named;
    for (const TacticalPlots& f : s.files) named += (named.empty() ? "player " : ", player ") + std::to_string(f.player) + " " + f.file;
    if (named.empty()) named = "player " + std::to_string(player) + " ";
    tactical_headers_.push_back("# tactical plot set " + std::to_string(s.number) + ": " + named + " (" + std::to_string(s.model.plot_count()) + " plots, " +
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
        s.model.dispatch({lua::story_type::kVictory, {t.faction}});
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
    tutorial_.skirmish_rules = false;  // retail clears it with the mode (0x28f320 [H])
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
    const bool live = st && h && st->exists(h);  // #21: h is set only with st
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
        const std::string via = "trigger:" + p.trigger.kind + "#" + std::to_string(p.trigger.index);
        if (const auto* type = tactical_name_event(p.kind)) {
            s.model.dispatch({*type, {p.trigger.type}});
            collect_set(s, s.number, via);
            continue;
        }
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
        // S4 (legacy docs/re/L1_S4_REMAINING.md §4.2): CAPTURE_STRUCTURE data1 = the structure, data2 = the new owner's faction.
        if (p.kind == TacticalStoryEvent::StructureCaptured) n.faction = faction_name(p.owner);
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
    s.model.for_each_plot([&](uint32_t p) {
        for (Script& sc : s.scripts)
            if (sc.plot == p) service_script_in(s, s.number, sc, frame, secs);
        s.model.service_plot(p);
        collect_set(s, s.number, "clock");
    });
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
    const int32_t local = s.player;  // the battle's local player, whichever plot asks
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
    // UNIT_PROXIMITY (0x455480 / 0x452030), in the local player's plots only (0x3271d0): every local-player object
    // without PROJECTILE is a candidate (Param1 empty: any; else its type must be listed); for each Param2 TYPE name (no
    // hint lookup), every live object of that type: fire when the 3D distance is strictly below Param3.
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
    }, local);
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

}  // namespace alamo::sim
