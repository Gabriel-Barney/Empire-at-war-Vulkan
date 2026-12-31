// Story flags, UI markers, queued triggers, save records and holocron (legacy docs/re/STORY.md).
#include "alamo/lua/story_model.hpp"

#include <algorithm>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/lua/lua_vm.hpp"

#include <lua.h>

namespace alamo::lua {

// ------------------------------------------------------------------------------------------ state

int32_t StoryModel::flag(std::string_view name) const {
    const auto it = flags_->find(ascii_upper(ascii_trim(name)));
    return it == flags_->end() ? kUndefinedFlag : it->second;
}

bool StoryModel::has_flag(std::string_view name) const { return flags_->count(ascii_upper(ascii_trim(name))) != 0; }

void StoryModel::set_flag(std::string_view name, int32_t value) { (*flags_)[ascii_upper(ascii_trim(name))] = value; }

// mcx8 t12 (legacy docs/re/MCX8_BINDINGS_PLAYERS_STORY.md "Add_Radar_Blip") [H]: the add always appends (no lookup of the name); the
// remove takes the first (oldest) blip with that name.
void StoryModel::add_blip(const StoryBlip& blip) { blips_.push_back(blip); }

bool StoryModel::remove_blip(std::string_view name) {
    for (size_t i = 0; i < blips_.size(); ++i)
        if (!blips_[i].name.empty() && ascii_iequals(blips_[i].name, name)) {
            blips_.erase(blips_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    return false;
}

// Galactic Add_Radar_Blip(planet): the planet's highlight switch (on twice = on).
void StoryModel::add_planet_blip(int32_t planet_object_id) {
    for (const StoryBlip& b : blips_)
        if (b.name.empty() && b.object_id == planet_object_id) return;
    blips_.push_back(StoryBlip{std::string(), planet_object_id});
}

bool StoryModel::remove_planet_blip(int32_t planet_object_id) {
    for (size_t i = 0; i < blips_.size(); ++i)
        if (blips_[i].name.empty() && blips_[i].object_id == planet_object_id) {
            blips_.erase(blips_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    return false;
}

void StoryModel::add_highlight(std::string_view name, int32_t object_id) {
    for (StoryHighlight& h : highlights_)
        if (ascii_iequals(h.name, name)) {
            h.object_id = object_id;
            return;
        }
    highlights_.push_back(StoryHighlight{std::string(name), object_id});
}

bool StoryModel::remove_highlight(std::string_view name) {
    for (size_t i = 0; i < highlights_.size(); ++i)
        if (ascii_iequals(highlights_[i].name, name)) {
            highlights_.erase(highlights_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    return false;
}

namespace {
std::string ai_flag_key(int32_t player, std::string_view name, int32_t location) {
    // mcx8 t12 (legacy docs/re/MCX8_BINDINGS_PLAYERS_STORY.md "Check_Story_Flag") [H]: the name as given, case kept.
    return std::to_string(player) + "|" + std::string(name) + "|" + std::to_string(location);
}
}  // namespace

void StoryModel::raise_ai_flag(int32_t player, std::string_view name, int32_t location_id) {
    ++ai_flags_[ai_flag_key(player, name, location_id)];
}

bool StoryModel::check_ai_flag(int32_t player, std::string_view name, int32_t location_id, bool reset) {
    const auto it = ai_flags_.find(ai_flag_key(player, name, location_id));
    if (it == ai_flags_.end()) return false;
    if (reset) ai_flags_.erase(it);
    return true;
}

// ------------------------------------------------------------------------------------------ Lua / CRC

size_t StoryModel::deliver_script_triggers(uint32_t plot, LuaVm& vm, std::string* err) {
    if (plot >= plots_.size()) return 0;
    std::vector<std::string> queue;
    queue.swap(plots_[plot].pending_script_triggers);  // triggers raised while delivering wait
    lua_State* L = vm.state();
    size_t n = 0;
    for (const std::string& name : queue) {
        if (vm.exit_requested()) break;  // a stopped plot script gets no more triggers (as call_script)
        lua_pushstring(L, "Story_Event_Trigger");
        lua_rawget(L, LUA_GLOBALSINDEX);
        if (lua_type(L, -1) != LUA_TFUNCTION) {
            lua_pop(L, 1);
            continue;
        }
        lua_pushlstring(L, name.data(), name.size());
        if (vm.protected_call(L, 1, 0) != 0) {  // runaway guard
            if (err) {
                const char* m = lua_tostring(L, -1);
                *err += std::string("Story_Event_Trigger(") + name + "): " + (m ? m : "error") + "\n";
            }
            lua_pop(L, 1);
        }
        ++n;
    }
    return n;
}

// ------------------------------------------------------------------------------------------ save / load (OI lua)

namespace {
void hash_param(StateHasher& h, const StoryParam& p) {
    h.u8(static_cast<uint8_t>(p.kind));
    h.str(p.text);
    h.i32(-1);  // constant: the removed id field (hash unchanged)
}

constexpr uint32_t kSaveVersion = 4;  // 4 (#2269): + fired_dropped_ for bounded fired_ window; 3: + blip
                                       // position; 2: + Story_Dialog of a Lua-edited event (Set_Dialog); only the current version loads
// limit: guard save decode: counts / string lengths, refuses
constexpr uint32_t kSaveMaxCount = 1u << 24;  // sanity bound for counts / string lengths

void put_str(ByteWriter& w, std::string_view s) {
    w.u32(static_cast<uint32_t>(s.size()));
    for (const char ch : s) w.u8(static_cast<uint8_t>(ch));
}
bool get_str(ByteReader& r, std::string& s) {
    const uint32_t n = r.u32();
    if (!r.ok() || n > kSaveMaxCount) return false;
    s.clear();
    for (uint32_t i = 0; i < n && r.ok(); ++i) s.push_back(static_cast<char>(r.u8()));
    return r.ok();
}
bool get_count(ByteReader& r, uint32_t& n) {
    n = r.u32();
    return r.ok() && n <= kSaveMaxCount;
}
void put_param(ByteWriter& w, const StoryParam& p) {
    w.u8(static_cast<uint8_t>(p.kind));
    put_str(w, p.text);
    w.i32(-1);  // constant: the removed id field (save bytes unchanged)
}
bool get_param(ByteReader& r, StoryParam& p) {
    const uint8_t k = r.u8();
    if (!r.ok() || k != static_cast<uint8_t>(StoryParam::Kind::Text)) return false;  // only text is produced
    p.kind = StoryParam::Kind::Text;
    if (!get_str(r, p.text)) return false;
    return r.i32() == -1 && r.ok();
}
void put_params(ByteWriter& w, const std::vector<StoryParam>& v) {
    w.u32(static_cast<uint32_t>(v.size()));
    for (const StoryParam& p : v) put_param(w, p);
}
bool get_params(ByteReader& r, std::vector<StoryParam>& v) {
    uint32_t n = 0;
    if (!get_count(r, n)) return false;
    v.assign(n, StoryParam{});
    for (StoryParam& p : v)
        if (!get_param(r, p)) return false;
    return true;
}
void put_strs(ByteWriter& w, const std::vector<std::string>& v) {
    w.u32(static_cast<uint32_t>(v.size()));
    for (const std::string& s : v) put_str(w, s);
}
bool get_strs(ByteReader& r, std::vector<std::string>& v) {
    uint32_t n = 0;
    if (!get_count(r, n)) return false;
    v.assign(n, std::string());
    for (std::string& s : v)
        if (!get_str(r, s)) return false;
    return true;
}
bool get_bool(ByteReader& r) { return r.u8() != 0; }
}  // namespace

// Layout (little endian): u32 version, clock (frame, time, paused), player; flags, objectives, blips, highlights, AI flags;
// u32 plot count, per plot (load order): name (checked), active, u32 event count, per event (index order): name (checked),
// state (the hash() fields in order), Lua-edited definition fields; pending script triggers; then the fired log.
// the record lists write() and hash() share (the event state of each event, then the flag / objective / blip /
// highlight / AI flag tables and the fired log). Each archive keeps its stream's encoding (the save's put_str strings and
// bytes for bools, StateHasher's own strings); a field marked Save is saved, not hashed. read() decodes the save layout
// (its current version only) on its own.
namespace story_records {

enum class In : uint8_t { Both, Save };

class Writer {
public:
    explicit Writer(ByteWriter& w) : w_(w) {}
    void b(bool v, In = In::Both) { w_.u8(v ? 1 : 0); }
    void u8(uint8_t v, In = In::Both) { w_.u8(v); }
    void u32(uint32_t v, In = In::Both) { w_.u32(v); }
    void i32(int32_t v, In = In::Both) { w_.i32(v); }
    void f32(float v, In = In::Both) { w_.f32(v); }
    void f64(double v, In = In::Both) { w_.f64(v); }
    void str(const std::string& v, In = In::Both) { put_str(w_, v); }
    void params(const std::vector<StoryParam>& v, In = In::Both) { put_params(w_, v); }
    void count(size_t n, In = In::Both) { w_.u32(static_cast<uint32_t>(n)); }

private:
    ByteWriter& w_;
};

class Hasher {
public:
    explicit Hasher(StateHasher& h) : h_(h) {}
    void b(bool v, In in = In::Both) {
        if (in == In::Both) h_.boolean(v);
    }
    void u8(uint8_t v, In in = In::Both) {
        if (in == In::Both) h_.u8(v);
    }
    void u32(uint32_t v, In in = In::Both) {
        if (in == In::Both) h_.u32(v);
    }
    void i32(int32_t v, In in = In::Both) {
        if (in == In::Both) h_.i32(v);
    }
    void f32(float v, In in = In::Both) {
        if (in == In::Both) h_.f32(v);
    }
    void f64(double v, In in = In::Both) {
        if (in == In::Both) h_.f64(v);
    }
    void str(const std::string& v, In in = In::Both) {
        if (in == In::Both) h_.str(v);
    }
    void params(const std::vector<StoryParam>&, In) {}  // saved only (the fired log's reward parameters)
    void count(size_t n, In in = In::Both) {
        if (in == In::Both) h_.u32(static_cast<uint32_t>(n));
    }

private:
    StateHasher& h_;
};

// One event's state (plot order, event index order): every field in the save and the CRC.
template <class Ar>
void visit(Ar& a, const StoryEventState& st) {
    a.b(st.enabled);
    a.b(st.fired);
    a.b(st.armed);
    a.u32(st.fire_count);
    a.u32(st.last_fire_frame);
    a.f64(st.activation_time);
    a.f64(st.timeout_at);
    a.f64(st.inactive_start);
    a.b(st.timer_init);
    a.f64(st.timer_last);
    a.f64(st.timer_acc);
    a.count(st.countdowns.size());
    for (const int32_t c : st.countdowns) a.i32(c);
    a.i32(st.count);
    a.i32(st.seen_level);
    a.u32(st.lua_edits);
}

// The tables after the plots in the CRC (before them in the save): flags, objectives, blips (a fixed position in the CRC
// only for a blip with no object), highlights, AI flags.
template <class Ar>
void visit_tables(Ar& a, const std::map<std::string, int32_t>& flags, const std::vector<StoryObjective>& objectives,
                  const std::vector<StoryBlip>& blips, const std::vector<StoryHighlight>& highlights,
                  const std::map<std::string, uint32_t>& ai_flags) {
    a.count(flags.size());
    for (const auto& [name, value] : flags) {
        a.str(name);
        a.i32(value);
    }
    a.count(objectives.size());
    for (const StoryObjective& o : objectives) {
        a.str(o.text);
        a.u8(static_cast<uint8_t>(o.state));
        a.b(o.battle_info);
    }
    a.count(blips.size());
    for (const StoryBlip& bl : blips) {
        a.str(bl.name);
        a.i32(bl.object_id);
        const In at = bl.object_id < 0 ? In::Both : In::Save;  // v3
        a.f32(bl.x, at);
        a.f32(bl.y, at);
        a.f32(bl.z, at);
    }
    a.count(highlights.size());
    for (const StoryHighlight& hl : highlights) {
        a.str(hl.name);
        a.i32(hl.object_id);
    }
    a.count(ai_flags.size());
    for (const auto& [key, count] : ai_flags) {
        a.str(key);
        a.u32(count);
    }
}

// The fired log entries (saved only; total count is hashed by StoryModel::hash).
template <class Ar>
void visit_fired_entries(Ar& a, const std::vector<StoryFired>& fired) {
    for (const StoryFired& f : fired) {
        a.u32(f.sequence, In::Save);
        a.u32(f.frame, In::Save);
        a.u32(f.plot, In::Save);
        a.u32(f.event, In::Save);
        a.str(f.plot_name, In::Save);
        a.str(f.event_name, In::Save);
        a.str(f.event_type, In::Save);
        a.str(f.reward_type, In::Save);
        a.params(f.reward_params, In::Save);
    }
}

}  // namespace story_records

void StoryModel::hash(StateHasher& h) const {
    story_records::Hasher a(h);
    h.u32(frame_);
    h.f64(time_);
    h.boolean(paused_);
    h.i32(player_);
    h.u32(static_cast<uint32_t>(plots_.size()));
    for (const StoryPlot& plot : plots_) {
        h.boolean(plot.active);
        h.u32(static_cast<uint32_t>(plot.events.size()));
        for (size_t i = 0; i < plot.events.size(); ++i) {
            story_records::visit(a, plot.state[i]);
            if (plot.state[i].lua_edits) {
                const StoryEventDef& def = plot.events[i];
                h.str(def.reward_type);
                h.u32(static_cast<uint32_t>(def.event_params.size()));
                for (const StoryParam& p : def.event_params) hash_param(h, p);
                h.u32(static_cast<uint32_t>(def.reward_params.size()));
                for (const StoryParam& p : def.reward_params) hash_param(h, p);
                h.u32(static_cast<uint32_t>(def.dialog.size()));
                for (const std::string& s : def.dialog) h.str(s);
            }
        }
        h.u32(static_cast<uint32_t>(plot.pending_script_triggers.size()));
    }
    story_records::visit_tables(a, *flags_, objectives_, blips_, highlights_, ai_flags_);
    h.u32(fired_dropped_ + static_cast<uint32_t>(fired_.size()));
}

void StoryModel::write(ByteWriter& w) const {
    w.u32(kSaveVersion);
    w.u32(frame_);
    w.f64(time_);
    w.u8(paused_ ? 1 : 0);
    w.i32(player_);
    story_records::Writer a(w);  // the record lists hash() walks too
    story_records::visit_tables(a, *flags_, objectives_, blips_, highlights_, ai_flags_);
    w.u32(static_cast<uint32_t>(plots_.size()));
    for (const StoryPlot& plot : plots_) {
        put_str(w, plot.name);
        w.u8(plot.active ? 1 : 0);
        w.u32(static_cast<uint32_t>(plot.events.size()));
        for (size_t i = 0; i < plot.events.size(); ++i) {
            const StoryEventDef& def = plot.events[i];
            const StoryEventState& st = plot.state[i];
            put_str(w, def.name);
            story_records::visit(a, st);
            if (st.lua_edits) {
                put_str(w, def.reward_type);
                put_params(w, def.event_params);
                put_params(w, def.reward_params);
                put_strs(w, def.dialog);
                put_str(w, def.story_dialog);
            }
        }
        put_strs(w, plot.pending_script_triggers);
    }
    w.u32(fired_dropped_);
    w.u32(static_cast<uint32_t>(fired_.size()));
    story_records::visit_fired_entries(a, fired_);
}

bool StoryModel::read(ByteReader& r) {
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("story (StoryModel)", version, {kSaveVersion})) return false;
    const uint32_t frame = r.u32();
    const double time = r.f64();
    const bool paused = get_bool(r);
    const int32_t player = r.i32();
    uint32_t n = 0;
    std::map<std::string, int32_t> flags;
    if (!get_count(r, n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        std::string name;
        if (!get_str(r, name)) return false;
        flags[name] = r.i32();
    }
    std::vector<StoryObjective> objectives;
    if (!get_count(r, n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        StoryObjective o;
        if (!get_str(r, o.text)) return false;
        const uint8_t s = r.u8();
        if (s > static_cast<uint8_t>(StoryObjectiveState::Failed)) return false;
        o.state = static_cast<StoryObjectiveState>(s);
        o.battle_info = get_bool(r);
        objectives.push_back(std::move(o));
    }
    std::vector<StoryBlip> blips;
    if (!get_count(r, n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        StoryBlip b;
        if (!get_str(r, b.name)) return false;
        b.object_id = r.i32();
        b.x = r.f32();
        b.y = r.f32();
        b.z = r.f32();
        blips.push_back(std::move(b));
    }
    std::vector<StoryHighlight> highlights;
    if (!get_count(r, n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        StoryHighlight b;
        if (!get_str(r, b.name)) return false;
        b.object_id = r.i32();
        highlights.push_back(std::move(b));
    }
    std::map<std::string, uint32_t> ai_flags;
    if (!get_count(r, n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        std::string key;
        if (!get_str(r, key)) return false;
        ai_flags[key] = r.u32();
    }
    if (!get_count(r, n) || n != plots_.size()) return false;
    std::vector<StoryPlot> plots = plots_;
    for (StoryPlot& plot : plots) {
        std::string name;
        if (!get_str(r, name) || name != plot.name) return false;
        plot.active = get_bool(r);
        uint32_t ne = 0;
        if (!get_count(r, ne) || ne != plot.events.size()) return false;
        for (size_t i = 0; i < plot.events.size(); ++i) {
            StoryEventDef& def = plot.events[i];
            StoryEventState& st = plot.state[i];
            if (!get_str(r, name) || name != def.name) return false;
            st.enabled = get_bool(r);
            st.fired = get_bool(r);
            st.armed = get_bool(r);
            st.fire_count = r.u32();
            st.last_fire_frame = r.u32();
            st.activation_time = r.f64();
            st.timeout_at = r.f64();
            st.inactive_start = r.f64();
            st.timer_init = get_bool(r);
            st.timer_last = r.f64();
            st.timer_acc = r.f64();
            uint32_t nc = 0;
            if (!get_count(r, nc)) return false;
            st.countdowns.assign(nc, 0);
            for (int32_t& c : st.countdowns) c = r.i32();
            st.count = r.i32();
            st.seen_level = r.i32();
            st.lua_edits = r.u32();
            if (st.lua_edits && (!get_str(r, def.reward_type) || !get_params(r, def.event_params) ||
                                 !get_params(r, def.reward_params) || !get_strs(r, def.dialog) ||
                                 !get_str(r, def.story_dialog)))
                return false;
        }
        if (!get_strs(r, plot.pending_script_triggers)) return false;
        plot.ai_notif_dirty = true;
    }
    const uint32_t fired_dropped = r.u32();
    std::vector<StoryFired> fired;
    if (!get_count(r, n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        StoryFired f;
        f.sequence = r.u32();
        f.frame = r.u32();
        f.plot = r.u32();
        f.event = r.u32();
        if (!get_str(r, f.plot_name) || !get_str(r, f.event_name) || !get_str(r, f.event_type) || !get_str(r, f.reward_type) ||
            !get_params(r, f.reward_params))
            return false;
        fired.push_back(std::move(f));
    }
    if (!r.ok()) return false;
    frame_ = frame;
    time_ = time;
    paused_ = paused;
    player_ = player;
    *flags_ = std::move(flags);
    objectives_ = std::move(objectives);
    blips_ = std::move(blips);
    highlights_ = std::move(highlights);
    ai_flags_ = std::move(ai_flags);
    plots_ = std::move(plots);
    fired_ = std::move(fired);
    fired_dropped_ = fired_dropped;
    // GALACTIC_DIALOGS §2.8: the holocron's load reader loads the dialog scripts again; the plot load already asked for the
    // XML names, so only the Lua-set ones (Set_Dialog) are asked for here.
    for (const StoryPlot& plot : plots_)
        for (size_t i = 0; i < plot.events.size(); ++i)
            if (plot.state[i].lua_edits) request_dialog_load(plot.events[i].story_dialog);
    return true;
}

// ------------------------------------------------------------------------------------------ holocron (GALACTIC_DIALOGS §2.8)

uint64_t StoryHolocron::add(StoryHolocronEntry e) {
    e.id = next_id_++;
    const uint64_t id = e.id;
    entries_.insert(entries_.begin(), std::move(e));  // newest first, no de-duplication
    last_add_frame_ = entries_.front().frame;  // 0x47ded0, independent of Story_Dialog_Popup
    return id;
}

bool StoryHolocron::remove_tag(std::string_view tag) {
    for (size_t i = 0; i < entries_.size(); ++i)
        if (entries_[i].tag == tag) {
            entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    return false;
}

bool StoryHolocron::complete_tag(std::string_view tag) {
    for (StoryHolocronEntry& e : entries_)
        if (e.tag == tag) {
            e.completed = true;
            return true;
        }
    return false;
}

void StoryHolocron::mark_read(size_t index) {
    if (index < entries_.size()) entries_[index].read = true;
}

size_t StoryHolocron::index_of(uint64_t id) const {
    for (size_t i = 0; i < entries_.size(); ++i)
        if (entries_[i].id == id) return i;
    return SIZE_MAX;
}

const std::vector<std::string>& StoryHolocron::lines(const StoryHolocronEntry& e) const {
    if (e.model && e.plot < e.model->plot_count() && e.event < e.model->plot(e.plot).events.size())
        return e.model->plot(e.plot).events[e.event].dialog;
    return e.detached_lines;
}

void StoryHolocron::detach(const StoryModel* model) {
    for (StoryHolocronEntry& e : entries_)
        if (e.model == model) {
            e.detached_lines = lines(e);
            e.model = nullptr;
            e.ref_set = -1;
        }
}

void StoryHolocron::clear() {
    entries_.clear();
    log_.clear();
    next_id_ = 1;
    last_add_frame_ = 0;
}

namespace {
constexpr uint32_t kHolocronVersion = 2;  // #2521: last addition frame
}  // namespace

// Layout: u32 version, u64 next id, u32 last add frame, u32 count, per record (newest first): id, dialog, var, tag, chapter, frame,
// flags (completed, read, auto-tag), the reference (i32 set number, -1 = none; plot, event) and, without one, the lines.
void StoryHolocron::write(ByteWriter& w, const std::function<int32_t(const StoryModel*)>& set_of) const {
    w.u32(kHolocronVersion);
    w.u64(next_id_);
    w.u32(last_add_frame_);
    w.u32(static_cast<uint32_t>(entries_.size()));
    for (const StoryHolocronEntry& e : entries_) {
        w.u64(e.id);
        put_str(w, e.dialog);
        put_str(w, e.var);
        put_str(w, e.tag);
        w.i32(e.chapter);
        w.u32(e.frame);
        w.u8(e.completed ? 1 : 0);
        w.u8(e.read ? 1 : 0);
        w.u8(e.auto_tag ? 1 : 0);
        const int32_t set = e.model && set_of ? set_of(e.model) : (e.model ? -1 : e.ref_set);
        w.i32(set);
        w.u32(e.plot);
        w.u32(e.event);
        if (set < 0) put_strs(w, lines(e));
    }
}

bool StoryHolocron::read(ByteReader& r) {
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("story (StoryHolocron)", version, {kHolocronVersion})) return false;
    const uint64_t next = r.u64();
    const uint32_t last_add_frame = r.u32();
    uint32_t n = 0;
    if (!get_count(r, n)) return false;
    std::vector<StoryHolocronEntry> entries(n);
    for (StoryHolocronEntry& e : entries) {
        e.id = r.u64();
        if (!get_str(r, e.dialog) || !get_str(r, e.var) || !get_str(r, e.tag)) return false;
        e.chapter = r.i32();
        e.frame = r.u32();
        e.completed = get_bool(r);
        e.read = get_bool(r);
        e.auto_tag = get_bool(r);
        e.ref_set = r.i32();
        e.plot = r.u32();
        e.event = r.u32();
        if (e.ref_set < 0 && !get_strs(r, e.detached_lines)) return false;
        if (!r.ok()) return false;
    }
    entries_ = std::move(entries);
    log_.clear();
    next_id_ = next;
    last_add_frame_ = last_add_frame;
    return true;
}

void StoryHolocron::relink(int32_t set, const StoryModel* model) {
    for (StoryHolocronEntry& e : entries_)
        if (e.ref_set == set && set >= 0 && model && e.plot < model->plot_count() && e.event < model->plot(e.plot).events.size())
            e.model = model;
}

}  // namespace alamo::lua
