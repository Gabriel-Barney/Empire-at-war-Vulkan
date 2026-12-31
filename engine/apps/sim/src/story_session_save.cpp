#include "story_session_impl.hpp"

#include "story_session_records.hpp"  // #151: the save / CRC field lists

#include <algorithm>
#include <span>

#include "alamo/core/log.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/lua/script_save.hpp"       // story.lua v4 script blocks
#include "alamo/sim/save_session.hpp"  // N1: write_system
#include "alamo/objects/type_remap.hpp"

namespace alamo::sim {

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
    h.u32(triggers_.total());
    if (const auto* goals = holocron(); goals && (goals->size() || goals->last_add_frame())) {
        h.u32(static_cast<uint32_t>(goals->size()));
        h.u32(goals->last_add_frame());
    }
    lua_->players.hash(h);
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

// ------------------------------------------------------------------------------------ N1 save / load
// (owner: n1-host) SimHost chunks "story", "story.lua", "story.bridge", "story.players" (story_session.hpp).
namespace {

// 2 (stage 2): + the attached tactical story; 3: + the holocron list (GALACTIC_DIALOGS §2.8). Only the current version
// loads (docs/DECISIONS.md "Save versions: only the current one until 1.0").
constexpr uint32_t kStorySaveVersion = 13;  // 13 (#2269): triggers_.dropped and lua_messages_.dropped for bounded log windows; 12 (#2179): the tactical set's list of plots files at the end; 11 (#1214): the tactical set's sandbox plot name after the sandbox spawner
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
    w.u32(triggers_.dropped);
    write_triggers(w, triggers_.entries);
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
    w.u64(lua_messages_.dropped);
    write_strings(w, lua_messages_.entries);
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
    w.u64(t.start_frame).u32(t.start_particle_seq).f64(t.spf);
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
    const std::span<const TacticalPlots> files = tactical_plots();  // v12 (#2179)
    w.u32(static_cast<uint32_t>(files.size()));
    for (const TacticalPlots& f : files) w.i32(f.player).str(f.file);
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
    const uint32_t triggers_dropped = r.u32();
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
    if (!read_strings(r, lines)) return false;
    const uint64_t lua_messages_dropped = r.u64();
    if (!read_strings(r, lua_messages) || !r.ok()) return false;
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
    uint32_t tac_start_particle_seq = 0;
    double tac_spf = 0.0;
    TacticalResume tac_id;
    SetIn tac_set;
    std::span<const uint8_t> own_bridge;
    std::vector<Tactical::Pending> pending;
    const bool has_tac = r.boolean();
    if (has_tac) {
        tac_start = r.u64();
        tac_start_particle_seq = r.u32();
        tac_spf = r.f64();
        has_set = r.boolean();
        if (has_set) {
            tac_id.has_set = true;
            if (!read_plot_set(r, tac_set)) return false;
            tac_id.player = tac_set.player;
            tac_id.number = tac_set.number;
            if (tactical_) {  // pass 2: the rebuilt battle's tactical set must be the saved one
                const Set* s = tactical_->set.get();
                if (!s || s->player != tac_id.player || s->number != tac_id.number ||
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
        tac_id.files.resize(read_count(r));  // v12 (#2179)
        for (TacticalPlots& f : tac_id.files) {
            f.player = r.i32();
            f.file = r.str();
        }
    }
    if (!r.ok() || !r.done()) return false;
    if (tactical_ && (!has_tac || has_set != (tactical_->set != nullptr) || has_own != (tactical_->own_bridge != nullptr)))
        return false;  // a battle the save does not have, or another tactical story
    if (tactical_ && tactical_->set && (tactical_->set->sandbox_plot != tac_id.sandbox_plot || tactical_->set->files != tac_id.files))
        return false;  // pass 2 (#1214, #2179)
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
        if (sets[i].fired_seen > s.model.fired_total()) return false;
    }
    if (tactical_ && has_set) {
        Set& s = *tactical_->set;
        ByteReader mr(tac_set.model);
        if (!s.model.read(mr) || !mr.ok() || !mr.done() || tac_set.fired_seen > s.model.fired_total()) return false;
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
        tactical_->start_particle_seq = tac_start_particle_seq;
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
    triggers_.dropped = triggers_dropped;
    triggers_.entries = std::move(triggers);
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
    lua_->log_dropped = 0;
    lines_ = std::move(lines);
    lua_messages_.dropped = lua_messages_dropped;
    lua_messages_.entries = std::move(lua_messages);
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
    write_system(lua_->players, w);
}

bool StorySession::read_players(ByteReader& r) {
    return read_system(lua_->players, r);
}

void StorySession::write_presentation(ByteWriter& w) const { write_system(lua_->presentation, w); }  // N1 stage 2
bool StorySession::read_presentation(ByteReader& r) { return read_system(lua_->presentation, r); }

}  // namespace alamo::sim
