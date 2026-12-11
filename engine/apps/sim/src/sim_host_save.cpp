// N1 save / load of a SimHost session (owner: n1-host). Chunk list and load procedure: save_session.hpp.
#include <algorithm>
#include <optional>
#include <stdexcept>

#include "alamo/core/type_remap.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/core/log.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/script_remaining.hpp"  // GlobalValueStore, process_global_values
#include "alamo/lua/script_save.hpp"       // the GameScoring script block
#include "alamo/objects/type_remap.hpp"
#if defined(ALAMO_LUA_PLAYERS)
#include "alamo/lua/players.hpp"
#endif
#endif

namespace alamo::sim {

namespace {

constexpr uint32_t kChunkVersion = 1;  // envelope version of every host chunk (sub-systems version their own bytes)
// "frame" chunk version (chunk header and its leading u32). 2: GalacticMode::write_state no longer carries the
// pre-S3 income cadence (u32 interval, u64 next income frame, u64 income events); a version-1 save is refused.
constexpr uint32_t kFrameChunkVersion = 2;
// limit: guard save decode: counts, refuses
constexpr uint32_t kMaxCount = 1u << 24;

constexpr uint32_t kScoringSaveVersion = 1;  // the "scoring" chunk's own bytes

bool valid_name(std::string_view n) {
    if (n.empty()) return false;
    for (const char c : n)
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') return false;
    return true;
}

void write_ids(ByteWriter& w, const std::vector<ObjectId>& ids) {
    w.u32(static_cast<uint32_t>(ids.size()));
    for (const ObjectId id : ids) w.i32(id);
}

bool read_ids(ByteReader& r, std::vector<ObjectId>& ids) {
    const uint32_t n = r.u32();
    if (!r.ok() || n > kMaxCount) return false;
    ids.assign(n, kNoObjectId);
    for (ObjectId& id : ids) id = r.i32();
    return r.ok();
}

}  // namespace

// ------------------------------------------------------------------------------------------ descriptor
SessionDescriptor SimHost::session() const {
    SessionDescriptor d = session_;
    d.seed = cfg_.seed;
    d.players = cfg_.players;
    d.scheduler = cfg_.scheduler;
    d.story_crc = cfg_.story_crc;
    if (d.writer.empty()) d.writer = "alamo engine (N1 stage 2)";
    return d;
}

// This order is also the dependency order for loading. The session descriptor is checked
// separately before either pass, including before the type remap is installed.
struct SimHost::BuiltinChunk {
    const char* name;
    uint32_t version;
    bool (*present)(const SimHost&);
    bool (*write)(const SimHost&, ByteWriter&, std::string&);
    bool (*read)(SimHost&, ByteReader&);

    static std::span<const BuiltinChunk> all() {
        static constexpr auto always = [](const SimHost&) { return true; };
        static constexpr auto story = [](const SimHost& h) { return h.story_ != nullptr; };
        static constexpr BuiltinChunk chunks[] = {
            {"session", SessionDescriptor::kVersion, always,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.session().write(w); return true; }, nullptr},
            {"frame", kFrameChunkVersion, always,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.write_frame(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.read_frame(r); }},
            {"objects", kChunkVersion, always,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.write_objects(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.read_objects(r); }},
            {"spatial", kChunkVersion, [](const SimHost& h) { return h.has_tactical_mode(); },
             [](const SimHost& h, ByteWriter& w, std::string&) { h.write_spatial(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.read_spatial(r); }},
            {"galactic.state", kChunkVersion, always,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.write_galactic(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.read_galactic(r); }},
            {"players", kChunkVersion, always,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.write_players(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.read_players(r); }},
            {"rng", kChunkVersion, always,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.random_.write(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.random_.read(r); }},
            {"commands", kChunkVersion, always,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.pipeline_->write(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.pipeline_->read(r); }},
            {"globals", kChunkVersion, always,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.write_globals(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.read_globals(r); }},
            {"story", kChunkVersion, story,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.story_->write(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.story_->read(r); }},
            {"story.lua", kChunkVersion, story,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.story_->write_scripts(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.story_->read_scripts(r); }},
            {"story.bridge", kChunkVersion, story,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.story_->write_bridge(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.story_->read_bridge(r); }},
            {"story.players", kChunkVersion, story,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.story_->write_players(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.story_->read_players(r); }},
            {"story.presentation", kChunkVersion, story,
             [](const SimHost& h, ByteWriter& w, std::string&) { h.story_->write_presentation(w); return true; },
             [](SimHost& h, ByteReader& r) { return h.story_->read_presentation(r); }},
            {"scoring", kChunkVersion, [](const SimHost& h) { return h.scoring_configured(); },
             [](const SimHost& h, ByteWriter& w, std::string& why) { return h.write_scoring(w, &why); },
             [](SimHost& h, ByteReader& r) { return h.read_scoring(r); }},
            {"object_scripts", kChunkVersion, [](const SimHost& h) { return h.object_scripts_ != nullptr; },
             [](const SimHost& h, ByteWriter& w, std::string& why) { return h.object_scripts_->write(w, &why); },
             [](SimHost& h, ByteReader& r) {
                 // The rebuild pushes the battle store before pass 2 restores every store.
                 if (h.load_base_depth_ != 0) return true;
                 std::string why;
                 if (h.object_scripts_->read(r, &why)) return true;
                 log::write(log::Level::Warn, "sim", "load: object_scripts: " + why);
                 return false;
             }},
        };
        return chunks;
    }
};

void SimHost::add_save_participant(SaveParticipant p) {
    if (!valid_name(p.name)) throw std::invalid_argument("save participant: bad chunk name '" + p.name + "'");
    if (!p.write || !p.read) throw std::invalid_argument("save participant " + p.name + ": write and read are required");
    for (const BuiltinChunk& chunk : BuiltinChunk::all())
        if (p.name == chunk.name) throw std::invalid_argument("save participant: '" + p.name + "' is a host chunk name");
    for (const SaveParticipant& q : participants_)
        if (q.name == p.name) throw std::invalid_argument("save participant: duplicate chunk name '" + p.name + "'");
    participants_.push_back(std::move(p));
}

void SimHost::remove_save_participant(std::string_view name) {
    participants_.erase(std::remove_if(participants_.begin(), participants_.end(),
                                       [name](const SaveParticipant& p) { return p.name == name; }),
                        participants_.end());
}

bool SimHost::save_allowed(std::string* why) const {
    auto no = [why](std::string m) {
        if (why) *why = std::move(m);
        return false;
    };
    if (modes_.empty()) return no("no session running");
    // Stage 2: a tactical mode saves when an attached system can push it again at load (SaveParticipant::rebuild).
    if (has_tactical_mode() &&
        std::none_of(participants_.begin(), participants_.end(), [](const SaveParticipant& p) { return static_cast<bool>(p.rebuild); }))
        return no("a tactical mode is on the stack but no attached system can rebuild it at load (no battle host)");
    if (story_) {
        const std::string b = story_->save_blocker();
        if (!b.empty()) return no(b);
    }
    // game-object Lua scripts are saved ("object_scripts", legacy docs/re/OBJECT_SCRIPTS.md §2.6), so they no longer block.
    for (const SaveParticipant& p : participants_)
        if (p.blocker) {
            const std::string b = p.blocker();
            if (!b.empty()) return no(p.name + ": " + b);
        }
    return true;
}

// ---------------------------------------------------------------------------------------- host chunks
void SimHost::write_frame(ByteWriter& w) const {
    w.u32(kFrameChunkVersion);
    w.u64(frame_).u64(batch_crc_).u64(applied_).u64(rejected_);
    const auto depth = static_cast<uint32_t>(modes_.depth());
    w.u32(depth);
    for (uint32_t i = depth; i-- > 0;) {  // bottom -> top
        const GameMode& m = modes_.at(i);
        put_section(w, [&m](ByteWriter& sub) { m.write_state(sub); });
    }
}

bool SimHost::read_frame(ByteReader& r) {
    if (r.u32() != kFrameChunkVersion) return false;
    const uint64_t frame = r.u64(), batch = r.u64(), applied = r.u64(), rejected = r.u64();
    const uint32_t depth = r.u32();
    const auto have = static_cast<uint32_t>(modes_.depth());
    // Load pass 1 (load_base_depth_ != 0): the bottom modes only, the saved upper ones are pushed by the rebuild.
    if (!r.ok() || (load_base_depth_ ? (depth < load_base_depth_ || have != load_base_depth_) : depth != have)) return false;
    for (uint32_t k = 0; k < have; ++k) {  // bottom -> top
        GameMode& m = modes_.at(have - 1 - k);
        if (!get_section(r, [&m](ByteReader& sub) { return m.read_state(sub); })) return false;
    }
    if (!r.ok() || (!load_base_depth_ && !r.done())) return false;
    frame_ = frame;
    batch_crc_ = batch;
    applied_ = applied;
    rejected_ = rejected;
    return true;
}

void SimHost::write_objects(ByteWriter& w) const {
    w.u32(kChunkVersion);
    w.i32(modes_.ids().next());
    const auto depth = static_cast<uint32_t>(modes_.depth());
    w.u32(depth);
    for (uint32_t i = depth; i-- > 0;) {
        const GameMode& m = modes_.at(i);
        w.u8(static_cast<uint8_t>(m.kind()));
        put_section(w, [&m](ByteWriter& sub) { m.primary().write(sub); });  // secondary stores: cosmetic, not saved
    }
}

bool SimHost::read_objects(ByteReader& r) {
    if (r.u32() != kChunkVersion) return false;
    const ObjectId next = r.i32();
    const uint32_t depth = r.u32();
    const auto have = static_cast<uint32_t>(modes_.depth());
    if (!r.ok() || next < 1 || (load_base_depth_ ? (depth < load_base_depth_ || have != load_base_depth_) : depth != have)) return false;
    for (uint32_t k = 0; k < have; ++k) {  // bottom -> top
        GameMode& m = modes_.at(have - 1 - k);
        if (r.u8() != static_cast<uint8_t>(m.kind())) return false;
        if (!get_section(r, [&m](ByteReader& sub) { return m.primary().read(sub); })) return false;
    }
    if (!r.ok() || (!load_base_depth_ && !r.done())) return false;
    modes_.ids().set_next(next);
    return true;
}

bool SimHost::has_tactical_mode() const {
    for (size_t i = 0; i < modes_.depth(); ++i)
        if (modes_.at(i).tactical()) return true;
    return false;
}

// "spatial": per mode bottom -> top a tactical flag + that mode's TreeSet (the CRC "spatial" covers the top tactical one).
void SimHost::write_spatial(ByteWriter& w) const {
    w.u32(kChunkVersion);
    const auto depth = static_cast<uint32_t>(modes_.depth());
    w.u32(depth);
    for (uint32_t i = depth; i-- > 0;) {
        const auto* tm = dynamic_cast<const TacticalMode*>(&modes_.at(i));
        w.boolean(tm != nullptr);
        if (tm) put_section(w, [tm](ByteWriter& sub) { write_system(tm->trees(), sub); });
    }
}

bool SimHost::read_spatial(ByteReader& r) {
    if (r.u32() != kChunkVersion) return false;
    const uint32_t depth = r.u32();
    if (!r.ok() || depth != modes_.depth()) return false;
    for (uint32_t i = depth; i-- > 0;) {
        auto* tm = dynamic_cast<TacticalMode*>(&modes_.at(i));
        if (r.boolean() != (tm != nullptr) || !r.ok()) return false;
        if (tm && !get_section(r, [tm](ByteReader& sub) { return read_system(tm->trees(), sub); })) return false;
    }
    return r.ok() && r.done();
}

void SimHost::write_galactic(ByteWriter& w) const {
    w.u32(kChunkVersion);
    const GalacticMode* g = modes_.empty() ? nullptr : dynamic_cast<const GalacticMode*>(&modes_.at(modes_.depth() - 1));
    const galactic::GalacticSim* s = g ? g->sim() : nullptr;
    w.boolean(s != nullptr);
    if (s) put_section(w, [s](ByteWriter& sub) { s->write(sub); });
}

bool SimHost::read_galactic(ByteReader& r) {
    if (r.u32() != kChunkVersion) return false;
    GalacticMode* g = galactic_mode();
    galactic::GalacticSim* s = g ? g->sim() : nullptr;
    const bool has = r.boolean();
    if (!r.ok() || has != (s != nullptr)) return false;
    if (s && !get_section(r, [s](ByteReader& sub) { return s->read(sub); })) return false;
    return r.ok() && r.done();
}

void SimHost::write_players(ByteWriter& w) const {
    w.u32(kChunkVersion);
    w.u32(cfg_.players);
    for (uint32_t p = 0; p < cfg_.players; ++p) write_ids(w, selection_[p]);
    w.boolean(groups_used_);
    for (uint32_t p = 0; p < cfg_.players; ++p)
        for (const std::vector<ObjectId>& g : groups_[p]) write_ids(w, g);
}

bool SimHost::read_players(ByteReader& r) {
    if (r.u32() != kChunkVersion) return false;
    if (r.u32() != cfg_.players || !r.ok()) return false;
    std::vector<std::vector<ObjectId>> sel(cfg_.players);
    std::vector<std::array<std::vector<ObjectId>, 10>> groups(cfg_.players);
    for (uint32_t p = 0; p < cfg_.players; ++p)
        if (!read_ids(r, sel[p])) return false;
    const bool used = r.boolean();
    for (uint32_t p = 0; p < cfg_.players; ++p)
        for (std::vector<ObjectId>& g : groups[p])
            if (!read_ids(r, g)) return false;
    if (!r.ok() || !r.done()) return false;
    selection_ = std::move(sel);
    groups_ = std::move(groups);
    groups_used_ = used;
    return true;
}

void SimHost::write_globals(ByteWriter& w) const {
    w.u32(kChunkVersion);
#ifdef ALAMO_SIM_HAVE_STORY
    w.boolean(true);
    put_section(w, [this](ByteWriter& sub) { global_values_.write(sub); });
    put_section(w, [](ByteWriter& sub) { lua::process_global_values().write(sub); });  // VMs without a session table
#else
    w.boolean(false);
#endif
}

bool SimHost::read_globals(ByteReader& r) {
    if (r.u32() != kChunkVersion) return false;
    const bool has = r.boolean();
#ifdef ALAMO_SIM_HAVE_STORY
    if (!r.ok() || !has) return false;
    // Parsed into scratch tables first: the chunk loads both or neither.
    lua::GlobalValueStore session, process;
    if (!get_section(r, [&session](ByteReader& sub) { return session.read(sub); })) return false;
    if (!get_section(r, [&process](ByteReader& sub) { return process.read(sub); })) return false;
    if (!r.done()) return false;
    global_values_ = std::move(session);
    lua::process_global_values() = std::move(process);
    return true;
#else
    return r.ok() && !has && r.done();
#endif
}

// "scoring" (legacy docs/re/LUA_SAVE.md; legacy docs/re/GAME_SCORING.md §6): u32 envelope, u32 kScoringSaveVersion, str script name, u8 has VM
// (false: released before the save); with a VM: u32 length + the lua::write_script_block bytes, u8 own player world
// (+ u32 length + LuaPlayerWorld::write: the world start_galactic gives the VM while no story runs); then the queued
// Game_Mode_Starting_Event (mode, map) pairs, the tapped galactic events not delivered yet, the failed flag and the
// service / call / release counters. The load reads the block into the rebuilt session's scoring VM (ScriptLoad::Any:
// its new-game state is replaced whole, the host attachments - GlobalValue, players, bridge, presentation - kept).
bool SimHost::scoring_configured() const {
#ifdef ALAMO_SIM_HAVE_STORY
    return !scoring_name_.empty() && scoring_files_ != nullptr;
#else
    return false;
#endif
}

bool SimHost::write_scoring(ByteWriter& w, std::string* err) const {
    w.u32(kChunkVersion).u32(kScoringSaveVersion);
    w.str(scoring_name_);
#ifdef ALAMO_SIM_HAVE_STORY
    w.boolean(scoring_vm_ != nullptr);
    if (scoring_vm_) {
        ByteWriter block;
        lua::write_script_block(block, *scoring_vm_);
        if (!scoring_vm_->save_error().empty()) {
            if (err) *err = "GameScoring script " + scoring_name_ + ": " + scoring_vm_->save_error();
            return false;
        }
        w.u32(static_cast<uint32_t>(block.size())).raw(block.bytes());
#if defined(ALAMO_LUA_PLAYERS)
        w.boolean(scoring_players_ != nullptr);
        if (scoring_players_) put_section(w, [this](ByteWriter& sub) { scoring_players_->write(sub); });
#else
        w.boolean(false);
#endif
    }
    w.u32(static_cast<uint32_t>(scoring_starts_.size()));
    for (const auto& [mode, map] : scoring_starts_) w.str(mode).str(map);
    w.u32(static_cast<uint32_t>(scoring_events_.size()));
    for (const galactic::GalacticEvent& e : scoring_events_) {
        w.i32(e.frame).u8(static_cast<uint8_t>(e.kind)).i32(e.player).i32(e.other_player);
        w.u32(e.planet).u32(e.other_planet).u32(e.fleet).u32(e.type).i32(e.object).i32(e.value);
    }
    w.boolean(scoring_failed_);
    w.u64(scoring_services_).u64(scoring_calls_).u64(scoring_releases_);
#else
    (void)err;
    w.boolean(false);
#endif
    return true;
}

bool SimHost::read_scoring(ByteReader& r) {
    if (r.u32() != kChunkVersion || r.u32() != kScoringSaveVersion) return false;
    const std::string name = r.str();
    const bool has_vm = r.boolean();
    if (!r.ok() || name != scoring_name_) return false;
#ifdef ALAMO_SIM_HAVE_STORY
    std::span<const uint8_t> block, world_bytes;
    bool own_players = false;
    if (has_vm) {
        const uint32_t n = r.u32();
        if (!r.ok() || n > r.remaining()) return false;
        block = r.raw(n);
        own_players = r.boolean();
        if (own_players) {
            const uint32_t pn = r.u32();
            if (!r.ok() || pn > r.remaining()) return false;
            world_bytes = r.raw(pn);
        }
    }
    const uint32_t ns = r.u32();
    if (!r.ok() || ns > kMaxCount) return false;
    std::vector<std::pair<std::string, std::string>> starts(ns);
    for (auto& [mode, map] : starts) {
        mode = r.str();
        map = r.str();
    }
    const uint32_t ne = r.u32();
    if (!r.ok() || ne > kMaxCount) return false;
    std::vector<galactic::GalacticEvent> events(ne);
    for (galactic::GalacticEvent& e : events) {
        e.frame = r.i32();
        const uint8_t kind = r.u8();
        if (kind >= static_cast<uint8_t>(galactic::GalacticEventKind::Count)) return false;
        e.kind = static_cast<galactic::GalacticEventKind>(kind);
        e.player = r.i32();
        e.other_player = r.i32();
        e.planet = r.u32();
        e.other_planet = r.u32();
        e.fleet = r.u32();
        e.type = objects::read_type_index(r);  // #144: through the active remap
        e.object = r.i32();
        e.value = r.i32();
    }
    const bool failed = r.boolean();
    const uint64_t services = r.u64(), calls = r.u64(), releases = r.u64();
    if (!r.ok() || !r.done()) return false;
    if (has_vm) {
        if (!scoring_vm_) return false;  // the rebuilt session has no scoring VM to restore into
#if defined(ALAMO_LUA_PLAYERS)
        if (own_players) {
            if (!scoring_players_) return false;
            ByteReader pr(world_bytes);
            if (!scoring_players_->read(pr) || !pr.ok() || !pr.done()) return false;
        }
#else
        (void)world_bytes;
        if (own_players) return false;
#endif
        ByteReader br(block);
        std::string e;
        if (!lua::read_script_block(br, *scoring_vm_, lua::ScriptLoad::Any, &e)) {
            log::write(log::Level::Warn, "sim", "load: GameScoring script " + scoring_name_ + ": " + e);
            return false;
        }
        scoring_seen_messages_ = scoring_vm_->messages().size();
        scoring_seen_errors_ = scoring_vm_->errors().size();
    } else {
        scoring_vm_.reset();  // released before the save
        scoring_players_.reset();
    }
    scoring_starts_ = std::move(starts);
    scoring_events_ = std::move(events);
    scoring_failed_ = failed;
    scoring_services_ = services;
    scoring_calls_ = calls;
    scoring_releases_ = releases;
    return true;
#else
    return !has_vm && r.ok() && r.done();
#endif
}

// -------------------------------------------------------------------------------------------- save
bool SimHost::save(SaveFile& out, std::string* err) const {
    std::string why;
    if (!save_allowed(&why)) {
        if (err) *err = "save not possible: " + why;
        return false;
    }
    SaveFile f;
    f.tick = frame_;
    f.description = (session_.campaign.empty() ? std::string("session") : session_.campaign) + ", frame " + std::to_string(frame_);
    for (const BuiltinChunk& chunk : BuiltinChunk::all()) {
        if (!chunk.present(*this)) continue;
        ByteWriter w;
        if (!chunk.write(*this, w, why)) {
            if (err) *err = "save not possible: " + why;
            return false;
        }
        f.add(chunk.name, chunk.version, w);
    }
    for (const SaveParticipant& p : participants_) {
        ByteWriter w;
        p.write(w);
        f.add(p.name, p.version, w);
    }
    out = std::move(f);
    return true;
}

// -------------------------------------------------------------------------------------------- load
namespace {
// #953: the chunks pass 1 of a battle load (load_base_depth_ != 0) may leave unread to their end; every other chunk it
// reads must be read to its end, or the load fails before the rebuild naming it. Pass 2 reads every chunk to its end.
struct FirstPassPartial {
    std::string_view chunk, reason;
};
constexpr FirstPassPartial kFirstPassPartialChunks[] = {
    {"frame", "pass 1 restores the bottom modes only; the upper modes' sections are read in pass 2, after the rebuild"},
    {"objects", "pass 1 restores the bottom modes' stores only; the upper modes' stores are read in pass 2"},
    {"object_scripts", "not read in pass 1: the battle's object-script store is pushed by the rebuild, pass 2 reads it"},
    {"anim", "not read in pass 1: its sections are per mode, and the battle's mode is pushed by the rebuild; pass 2 reads it"},
};

bool first_pass_partial(std::string_view chunk) {
    return std::any_of(std::begin(kFirstPassPartialChunks), std::end(kFirstPassPartialChunks),
                       [chunk](const FirstPassPartial& p) { return p.chunk == chunk; });
}
}  // namespace

// Reads every chunk this session expects (in dependency order: stores before the systems holding handles into them)
// and lists the outcome in `rep` (loaded / failed / missing / unexpected).
void SimHost::read_chunks(const SaveFile& in, LoadReport& rep) {
    // Snapshot presence before reading frame or objects can change the mode stack.
    std::vector<const BuiltinChunk*> active;
    for (const BuiltinChunk& chunk : BuiltinChunk::all())
        if (chunk.read && chunk.present(*this)) active.push_back(&chunk);

    std::vector<std::string> expected;
    auto load_one = [&](const std::string& name, uint32_t version, auto read) {
        expected.push_back(name);
        const SaveChunk* c = in.find(name);
        if (!c) {
            rep.missing.push_back(name);
            return;
        }
        ByteReader r(c->data);
        const bool ok = c->version == version && read(r) && r.ok() &&
                        (r.done() || (load_base_depth_ != 0 && first_pass_partial(name)));
        (ok ? rep.loaded : rep.failed).push_back(name);
    };
    for (const BuiltinChunk* chunk : active)
        load_one(chunk->name, chunk->version, [&](ByteReader& r) { return chunk->read(*this, r); });
    for (const SaveParticipant& p : participants_)
        load_one(p.name, p.version, [&](ByteReader& r) { return p.read(r); });
    for (const SaveChunk& c : in.chunks())
        if (c.name != "session" && std::find(expected.begin(), expected.end(), c.name) == expected.end())
            rep.unexpected.push_back(c.name);
}

bool SimHost::load(const SaveFile& in, std::string* err, LoadReport* report) {
    LoadReport rep;
    auto finish = [&](bool ok) {
        if (!ok && err) *err = rep.text();
        if (report) *report = rep;
        return ok;
    };
    loaded_with_different_data_ = false;  // set again below only when this load goes ahead that way
    if (modes_.empty()) {
        rep.descriptor_error = "no session to load into (rebuild the saved session first)";
        return finish(false);
    }
    if (frame_ != 0) {
        rep.descriptor_error = "the session already ran " + std::to_string(frame_) + " ticks (load needs a fresh session)";
        return finish(false);
    }
    SessionDescriptor saved;
    std::string e;
    if (!read_session(in, saved, &e)) {
        rep.descriptor_error = e;
        return finish(false);
    }
    rep.descriptor_error = SessionDescriptor::mismatch(saved, session());
    if (!rep.descriptor_error.empty()) {
        rep.different_data = SessionDescriptor::only_data_differs(saved, session());
        if (!rep.different_data || !allow_different_data_) return finish(false);
        // #144: a saved type the current data lacks refuses the load, by name; a list that moved or grew is read through
        // a TypeRemapScope (below) that maps every saved type index to the current one by name.
        if (std::string t = SessionDescriptor::type_list_change(saved, session()); !t.empty()) {
            rep.descriptor_error = std::move(t);
            return finish(false);
        }
        // D3: load anyway; the chunks below decide whether the state fits the current data.
        rep.descriptor_error.clear();
        rep.loaded_with_different_data = loaded_with_different_data_ = true;
    }

    // #144: the save's type list differs from ours (only past the Load anyway gate: different data never loads without
    // it): every chunk reads its type indices through the name map for the whole load, both passes and the rebuild.
    std::vector<uint32_t> type_map;
    std::optional<TypeRemapScope> remap;
    if (const SessionDescriptor now = session(); !saved.type_names.empty() && saved.type_names != now.type_names) {
        type_map = build_type_remap(saved.type_names, now.type_names);
        remap.emplace(type_map);
        rep.types_remapped = true;
    }

    // Stage 2: a save taken during a battle has more modes than the rebuilt session (save_session.hpp "LOADING A SAVE
    // TAKEN DURING A BATTLE"): pass 1 restores the bottom modes and the systems' own state, the participants rebuild the
    // upper modes, pass 2 reads everything.
    uint32_t saved_depth = 0;
    if (const SaveChunk* fc = in.find("frame"); fc && fc->version == kFrameChunkVersion) {
        ByteReader r(fc->data);
        (void)r.u32();
        for (int i = 0; i < 4; ++i) (void)r.u64();
        saved_depth = r.u32();
        if (!r.ok()) saved_depth = 0;
    }
    const auto have = static_cast<uint32_t>(modes_.depth());
    if (saved_depth != 0 && saved_depth < have) {
        rep.descriptor_error = "the save has " + std::to_string(saved_depth) + " modes, the rebuilt session " + std::to_string(have);
        return finish(false);
    }
    if (saved_depth > have) {
        LoadReport pass1;
        load_base_depth_ = have;
        read_chunks(in, pass1);
        load_base_depth_ = 0;
        // #920: a first-pass chunk that failed, stopped before its end (#953, kFirstPassPartialChunks aside) or is missing
        // stops the load before the rebuild, which would run on partly loaded state. Its chunks of the upper modes are "unexpected" here (their systems are made by the rebuild).
        if (!pass1.failed.empty() || !pass1.missing.empty()) {
            rep.failed = std::move(pass1.failed);
            rep.missing = std::move(pass1.missing);
            return finish(false);
        }
        const size_t n = participants_.size();  // rebuild callbacks may register new participants (not rebuilt again)
        for (size_t i = 0; i < n && i < participants_.size(); ++i) {
            const std::function<std::string()> rebuild = participants_[i].rebuild;
            const std::string name = participants_[i].name;
            if (!rebuild) continue;
            const std::string why = rebuild();
            if (!why.empty()) {
                rep.descriptor_error = "rebuild " + name + ": " + why;
                return finish(false);
            }
        }
        if (modes_.depth() != saved_depth) {
            rep.descriptor_error = "the save has " + std::to_string(saved_depth) + " modes, the session after the rebuild " +
                                   std::to_string(modes_.depth()) + " (no attached system rebuilt the saved battle)";
            return finish(false);
        }
    }
    rep.loaded.emplace_back("session");
    read_chunks(in, rep);
    if (rep.ok() && frame_ != in.tick) rep.descriptor_error = "frame chunk (" + std::to_string(frame_) + ") != save tick " +
                                                              std::to_string(in.tick);
    if (!rep.ok()) return finish(false);
    // #951: every chunk is read; each participant's finalize step once, in registration order (those a rebuild registered
    // included). Each callback is copied before it runs, so one that changes the participant list cannot invalidate it.
    for (size_t i = 0; i < participants_.size(); ++i)
        if (const std::function<void()> fin = participants_[i].finalize) fin();
    // The CRC log restarts at the loaded frame: the next tick first records the loaded state (tick_once).
    make_recorder();
    if (story_) story_->set_command_pipeline(pipeline_.get());
    return finish(true);
}

bool SimHost::replay_after_load(const commands::CommandRecording* rec, const commands::SavePoint& at, std::string* err) {
    if (!rec) {
        pipeline_->replay_from(nullptr);
        return true;
    }
    return pipeline_->replay_from_save(rec, at, err);
}

void SimHost::record_after_load(commands::CommandRecording* rec, const commands::SavePoint& at) {
    record_ = rec;
    if (!rec) {
        pipeline_->record_to(nullptr);
        return;
    }
    rec->seed = cfg_.seed;
    pipeline_->record_to(rec, at);
}

}  // namespace alamo::sim
