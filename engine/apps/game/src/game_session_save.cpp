#include "alamo/game/game_session.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>

#include "alamo/galactic/campaign.hpp"
#include "alamo/sim/save_session.hpp"
#include "alamo/sim/session_assembly.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/galactic/economy.hpp"
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
#include "alamo/ai/galactic_ai.hpp"
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
#include "alamo/sim/battle_ai.hpp"
#endif

namespace alamo::game {

// --- N1 / t09: save / load (game_session.hpp file comment) ---
namespace {

// 6 = #2149: a pause on the campaign map is a level of the galaxy's pause counter, not `paused`;
// 5 = #1014: the host's story fade and letterbox bars as a section after the build tab (set_overlay_writer);
// 4 = #1003: the galactic build tab (HUD +0x21ac, GALACTIC_DIALOGS §5.1.1) after banner_sent_; 3 = #921: the linked
// banner's Begin in flight (banner_sent_) after the presentation section; 2 = ref4 t01: the host's
// presentation state follows as a section (game_session.hpp, set_presentation_writer); 1 = none. Only the current version
// is read (docs/DECISIONS.md "Save versions: only the current one until 1.0").
constexpr uint32_t kGameChunkVersion = 6;
// Optional trailing "CHT1". Unmarked v6 saves keep their original bytes.
constexpr uint32_t kCheated = 0x31544843;

struct GameChunk {
    bool paused = false;
    bool pause_pending = false;
    bool invaded = false;
    bool choice_sent = false;
    uint64_t events_seen = 0;
    std::vector<uint8_t> presentation{};
    bool banner_sent = false;
    bool build_tab_space = false;
    std::vector<uint8_t> overlay{};
    bool cheated = false;
};

template <class PresFn, class OverlayFn>
void write_game_chunk(ByteWriter& w, const GameChunk& chunk, PresFn&& write_presentation, OverlayFn&& write_overlay) {
    w.u32(kGameChunkVersion);
    w.boolean(chunk.paused).boolean(chunk.pause_pending).boolean(chunk.invaded).boolean(chunk.choice_sent);
    w.u64(chunk.events_seen);
    put_section(w, std::forward<PresFn>(write_presentation));
    w.boolean(chunk.banner_sent);
    w.boolean(chunk.build_tab_space);  // v4 (#1003)
    put_section(w, std::forward<OverlayFn>(write_overlay));  // v5 (#1014)
    if (chunk.cheated) w.u32(kCheated);
}

bool read_game_chunk(ByteReader& r, GameChunk& out, std::string* err = nullptr) {
    auto fail = [err](std::string msg) {
        if (err) *err = std::move(msg);
        return false;
    };
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("game (GameSession)", version, {kGameChunkVersion}))
        return fail("unsupported game chunk version");
    out.paused = r.boolean();
    out.pause_pending = r.boolean();
    out.invaded = r.boolean();
    out.choice_sent = r.boolean();
    out.events_seen = r.u64();
    if (!get_section(r, [&](ByteReader& s) {
            const std::span<const uint8_t> b = s.raw(s.remaining());
            out.presentation.assign(b.begin(), b.end());
            return true;
        }))
        return fail("invalid game chunk presentation section");
    out.banner_sent = r.boolean();
    out.build_tab_space = r.boolean();  // v4 (#1003)
    if (!get_section(r, [&](ByteReader& s) {  // v5 (#1014)
            const std::span<const uint8_t> b = s.raw(s.remaining());
            out.overlay.assign(b.begin(), b.end());
            return true;
        }))
        return fail("invalid game chunk overlay section");
    if (!r.ok()) return fail("truncated game chunk");
    if (!r.done()) {
        if (r.u32() != kCheated || !r.done()) return fail("invalid game chunk trailer");
        out.cheated = true;
    }
    return true;
}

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
    write_game_chunk(
        w, {.paused = pause_.stopped,
            .pause_pending = pause_.pending || pause_.galaxy_wanted != pause_.galaxy,
            .invaded = invaded_,
            .choice_sent = choice_sent_,
            .events_seen = static_cast<uint64_t>(events_seen_),
            .banner_sent = banner_sent_,
            .build_tab_space = build_tab_source_ ? build_tab_source_() : loaded_build_tab_space_,
            .cheated = port_stats_.cheated},
        [this](ByteWriter& s) {
            if (presentation_writer_) presentation_writer_(s);
            else s.raw(loaded_presentation_);
        },
        [this](ByteWriter& s) {
            if (overlay_writer_) overlay_writer_(s);
            else s.raw(loaded_overlay_);
        });
}

bool GameSession::read_game_state(ByteReader& r) {
    GameChunk chunk;
    if (!read_game_chunk(r, chunk)) return false;
    port_stats_.cheated = chunk.cheated;
    banner_sent_ = chunk.banner_sent;
    loaded_build_tab_space_ = chunk.build_tab_space;
    loaded_overlay_ = std::move(chunk.overlay);
    overlay_taken_ = false;
    loaded_presentation_ = std::move(chunk.presentation);
    presentation_taken_ = false;
    pause_.stopped = chunk.paused;
    pause_.pending = chunk.pause_pending;
    invaded_ = chunk.invaded;
    choice_sent_ = chunk.choice_sent;
    events_seen_ = static_cast<size_t>(std::min<uint64_t>(chunk.events_seen, 0xFFFFFFFFull));  // tap_events clamps to the stream
    return true;
}

bool patch_game_chunk_presentation(SaveFile& sf, const std::vector<uint8_t>* presentation,
                                      std::optional<bool> build_tab_space, const std::vector<uint8_t>* overlay,
                                      std::string* err) {
    auto fail = [err](std::string msg) {
        if (err) *err = std::move(msg);
        return false;
    };
    const SaveChunk* g = sf.find("game");
    if (!g) return fail("game chunk missing");
    ByteReader r(g->data);
    GameChunk chunk;
    if (!read_game_chunk(r, chunk, err)) return false;
    const std::vector<uint8_t>& out_pres = presentation ? *presentation : chunk.presentation;
    if (build_tab_space) chunk.build_tab_space = *build_tab_space;
    const std::vector<uint8_t>& out_overlay = overlay ? *overlay : chunk.overlay;
    ByteWriter w;
    write_game_chunk(w, chunk, [&out_pres](ByteWriter& s) { s.raw(out_pres); },
                     [&out_overlay](ByteWriter& s) { s.raw(out_overlay); });
    if (!sf.replace("game", g->version, w)) return fail("failed to replace game chunk");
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

void GameSession::sync_ai_lane() {
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (battles_ && battles_->tactical_ai()) battles_->tactical_ai()->lane_sync();
#endif
}

CrcRecord GameSession::snapshot_crc_record() const {
    return host_ ? host_->snapshot_crc_record() : CrcRecord{};
}

void GameSession::commit_saved_crc(CrcRecord rec) {
    if (host_) host_->commit_crc_record(std::move(rec));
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
    // The player holds the level of the pause counter that is neither the battle prompt's nor the linked banner's.
    const int others = battles_ ? int{battles_->conflicts().holds_pause()} + int{battles_->linked_banner_up()} : 0;
    pause_.galaxy = pause_.galaxy_wanted = galaxy() && galaxy()->pause_count() > others;
    if (pauses_galaxy()) {
        pause_.galaxy_wanted = pause_.galaxy != pause_.pending;
        pause_.pending = false;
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
        pause_.stopped = pause_.pending = pause_.galaxy_wanted = false;  // a replay never stops (port_event)
    } else if (record) {
        host_->record_after_load(record, load_point_);
    }
    loaded_ = true;
    publish_diagnostics();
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
                                       bool allow_different_data, bool* different_data, StoryTextLookup story_text) {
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
    auto s = std::make_unique<GameSession>(data, js, std::move(spec), std::move(story_text));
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
