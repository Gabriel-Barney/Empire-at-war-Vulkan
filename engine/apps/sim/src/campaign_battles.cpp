#include "alamo/sim/campaign_battles.hpp"
#include "alamo/core/sim_crc.hpp"

#include <algorithm>
#include <cstdlib>

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/jobs/job_system.hpp"  // #109: the battle setup's background job
#include "alamo/objects/game_object_types.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/sim/sim_anim.hpp"  // L1/S4 wave 2a story hookup (SimAnimation::world)
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
#include "alamo/lua/players.hpp"  // TacticalGalacticContext
#endif
#include "save_io.hpp"  // N1 stage 2
#include "alamo/sim/battle_object_bridge.hpp"  // ref2 t04
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/sim/battle_script_hooks.hpp"  // #815
#endif
#if defined(ALAMO_SIM_HAVE_STORY) || defined(ALAMO_SIM_HAVE_TACTICAL_AI)
#include "alamo/lua/object_bridge.hpp"  // script_bridges
#endif

namespace alamo::sim {

// --- battle host (BT pass): the story-block gate in front of the ConflictManager (campaign_battles.hpp) ---
class CampaignBattles::ConflictGate final : public galactic::ConflictHooks {
public:
    explicit ConflictGate(CampaignBattles& b) : b_(&b) {}
    void on_space_conflict(PlanetIndex planet, int32_t attacker) override { b_->cm_->on_space_conflict(planet, attacker); }
    bool on_invade(int32_t attacker, PlanetIndex planet, std::span<const objects::ObjectHandle> units) override {
        // the last-invade vector 0x140a172b0 (InvadeEvent 0x48ff50, every id of the event; human invades only:
        // the AI's task-force invasions call Land_Invade directly) [port: any human invade reaching the conflict hooks].
        GalacticMode* g = b_->host_->galactic_mode();
        if (g && g->sim() && attacker >= 0 && static_cast<size_t>(attacker) < g->sim()->players().size() &&
            g->sim()->players()[static_cast<size_t>(attacker)].human)
            b_->lk_.last_invade.assign(units.begin(), units.end());
        return b_->cm_->on_invade(attacker, planet, units);
    }
    // 0x2b0350: `player` is attacker or defender of a record in either queue. a1j t05 [port]: a corruption mission's own
    // conflict does not count - it is the battle record, which the original keeps out of the queues until it starts
    // (0x52bf50 -> 0x28f590 clears the flag before queueing it), so it never feeds the story block.
    bool in_queued_conflict(int32_t player) const override {
        for (const auto* q : {&b_->cm_->space_queue(), &b_->cm_->land_queue()})
            for (const galactic::ConflictInfo& c : *q)
                if ((c.attacker == player || c.defender == player) && !b_->mission_record(c)) return true;
        return false;
    }
    void on_service_tail() override {
        // BT §1.4 step 2 (0x2be640): while the story block holds (GalacticSim::story_block: a linked battle record
        // waits and the local player is attacker or defender of a queued conflict) nothing of the conflict processing runs
        // this tick. [port] Not while a corruption mission's conflict is queued: the original starts that record at once,
        // the port runs it through the queue, so blocking would hold it forever.
        GalacticMode* g = b_->host_->galactic_mode();
        if (g && g->sim() && g->sim()->story_block() && !b_->mission_queued()) return;
        b_->cm_->on_service_tail();
    }

private:
    CampaignBattles* b_;
};

bool CampaignBattles::mission_record(const galactic::ConflictInfo& c) const {
    for (const CorruptionMission& m : corruption_queued_)
        if (m.planet == c.planet && m.player == c.attacker && m.kind == c.kind) return true;
    return false;
}

bool CampaignBattles::mission_queued() const {
    for (const auto* q : {&cm_->space_queue(), &cm_->land_queue()})
        for (const galactic::ConflictInfo& c : *q)
            if (mission_record(c)) return true;
    return false;
}
// --- end battle host ---

CampaignBattles::MapLoader CampaignBattles::file_map_loader(const FileProvider& files) {
    const FileProvider* f = &files;
    return [f](const std::string& name, terrain::MapData& out) { return terrain::load_map(*f, name, out); };
}

CampaignBattles::CampaignBattles(SimHost& host, const galactic::ConflictRules& rules, const BattleCatalog& catalog,
                                 MapLoader loader, CampaignBattleOptions options)
    : host_(&host), rules_(&rules), catalog_(&catalog), loader_(std::move(loader)), opt_(options) {}

CampaignBattles::~CampaignBattles() {
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (lua_close_wait_) lua_close_wait_();
#endif
    if (cm_) {  // N1: the save participants attach() registered
        host_->remove_save_participant("galactic.conflicts");
        host_->remove_save_participant("battles");
    }
    remove_battle_chunks();  // N1 stage 2
    host_->set_after_mode_update({});
    host_->set_before_commands({});  // sp3 t04
    host_->set_tactical_command_hook({});
    host_->set_select_all_hook({});        // q6
    host_->set_galactic_command_hook({});  // Int-final
    if (gate_)  // battle host: the story-block gate was installed in front of the manager
        if (GalacticMode* g = host_->galactic_mode(); g && g->sim() && g->sim()->conflict_hooks() == gate_.get()) g->sim()->set_conflict_hooks(nullptr);
    if (cm_) cm_->detach();
#ifdef ALAMO_SIM_HAVE_STORY
    if (story_fog_session_ && story_fog_session_ == host_->story()) {
        story_fog_session_->set_enable_fow_hook({});  // fog follow-up
        story_fog_session_->set_weather_objective_hook({});  // #1347
        story_fog_session_->set_victory_hooks({}, {});  // story t09
        story_fog_session_->set_tactical_reward_hook({});  // STY1 t06
    }
#endif
}

bool CampaignBattles::script_hidden(objects::ObjectId id) const {
    // #1171 (docs/re/HYPERSPACE_IN.md): the hyperspace arrival hides a ship through the same model switch as Lua Hide.
    if (battle_ && battle_->arrival_hidden(id)) return true;
#ifdef ALAMO_SIM_HAVE_STORY
    if (!battle_ || !story_bridge_) return false;
    const lua::ScriptObjectState* s = story_bridge_->find_state(id);
    return s && s->hidden;
#else
    (void)id;
    return false;
#endif
}

// The battle's Lua object bridges the presentation reads: the script bridge (story VMs and object scripts), then the
// tactical AI's when it is another one. Empty without a battle.
std::vector<const lua::ObjectBridge*> CampaignBattles::script_bridges() const {
    std::vector<const lua::ObjectBridge*> out;
    if (!battle_) return out;
#ifdef ALAMO_SIM_HAVE_STORY
    if (story_bridge_) out.push_back(story_bridge_.get());
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (ai_) {
        const lua::ObjectBridge* ab = &ai_->world().object_bridge();
        if (std::find(out.begin(), out.end(), ab) == out.end()) out.push_back(ab);
    }
#endif
    return out;
}

lua::BridgeHookSets CampaignBattles::script_hook_sets() const {
    lua::BridgeHookSets out;
    for (const lua::ObjectBridge* b : script_bridges()) out.objects.push_back(b);
#ifdef ALAMO_SIM_HAVE_STORY
    if (battle_) {
        out.hooks.push_back(&story_hooks_);
    }
#endif
    return out;
}

std::span<const std::string> CampaignBattles::hidden_sub_objects(objects::ObjectId id) const {
#if defined(ALAMO_SIM_HAVE_STORY) || defined(ALAMO_SIM_HAVE_TACTICAL_AI)
    // script_bridges() order without its vector (the render builder asks per object per frame).
    if (!battle_) return {};
    const lua::ObjectBridge* ai_bridge = nullptr;
    const lua::ObjectBridge* story_b = nullptr;
#ifdef ALAMO_SIM_HAVE_STORY
    story_b = story_bridge_.get();
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (ai_) ai_bridge = &ai_->world().object_bridge();
#endif
    const auto ask = [&](const lua::ObjectBridge* b) -> std::span<const std::string> {
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
        if (b == ai_bridge) return ai_->hidden_sub_objects(id);  // #634: the AI's published copy with the lane on
#endif
        return b->hidden_sub_objects(id);
    };
    if (story_b)
        if (const std::span<const std::string> v = ask(story_b); !v.empty()) return v;
    if (ai_bridge && ai_bridge != story_b)
        if (const std::span<const std::string> v = ask(ai_bridge); !v.empty()) return v;
#else
    (void)id;
#endif
    return {};
}

bool CampaignBattles::end_cinematic_hidden(objects::ObjectId id) const {
#ifdef ALAMO_SIM_HAVE_STORY
    // The bridge whose unit control applies the suspension (story_bridge_begin), so the hide is what the sim suspended.
    if (!battle_ || !story_bridge_) return false;
    const lua::ScriptObjectState* s = story_bridge_->find_state(id);
    return s && s->end_cinematic_suspended;
#else
    (void)id;
    return false;
#endif
}

bool CampaignBattles::attach(std::vector<std::string>* diag) {
    GalacticMode* g = host_->galactic_mode();
    if (!g || !g->sim()) {
        if (diag) diag->push_back("battles: no galactic campaign running");
        return false;
    }
    cm_ = std::make_unique<galactic::ConflictManager>(*g->sim(), *rules_, host_->random().synced(), opt_.conflict);
    cm_->pause = [this](bool raise) {
        GalacticMode* gm = host_->galactic_mode();
        if (!gm) return;
        if (raise) gm->push_pause();
        else gm->pop_pause();
    };
    cm_->start_battle = [this](const galactic::BattleRequest& r0) {
        // REMAINING_GAPS 6.4: the queued (linked) battle starts here (0x28f590 -> 0x28c640): the story flag is cleared
        // whether the battle is fought or falls back to auto-resolve.
        if (GalacticMode* gm = host_->galactic_mode(); gm && gm->sim()) gm->sim()->clear_linked_battle();
        if (!opt_.tactical) return false;
        galactic::BattleRequest r = r0;
        story_load_map(r);  // S4: STORY_LOAD_TACTICAL_MAP + SET_TACTICAL_MAP override (battle-load screen)
        terrain::MapData map;
        if (!loader_ || !loader_(r.map, map)) {
            log_.push_back("map " + r.map + " not loaded: battle auto-resolved");
            return false;
        }
        if (map.is_space() != (r.info.kind == galactic::ConflictKind::Space)) {
            log_.push_back("map " + r.map + " is not a " + std::string(map.is_space() ? "land" : "space") + " map: battle auto-resolved");
            return false;
        }
        pending_req_ = r;
        pending_map_ = std::move(map);
        pending_ = true;
        return true;
    };
    cm_->attach();
    // --- battle host (BT pass): optional S10 seams (campaign_battles.hpp CampaignBattleOptions "battle host") ---
    gate_ = std::make_unique<ConflictGate>(*this);  // BT §1.4 step 2: the manager runs unless the story block holds
    g->sim()->set_conflict_hooks(gate_.get());
    // BT §1.6 story lock: a locked human-involved conflict is fought. Source: the running story
    // (StorySession::autoresolve_locked); unlocked = the ConflictConfig answer (same as no decide callback).
    // mcx4 t07 (MCX4_RE_ANSWERS_GALACTIC Q7.4 / Q7.6): the story lock when a story runs, else the campaign's
    // Is_Autoresolve_Allowed; ConflictManager::autoresolve_locked adds the story campaign's exclusion pairs.
    cm_->story_lock = [this](const galactic::ConflictInfo& c) {
#ifdef ALAMO_SIM_HAVE_STORY
        if (const StorySession* s = host_->story()) return s->autoresolve_locked(c.planet);
#endif
        const GalacticMode* gm = host_->galactic_mode();
        return gm && gm->sim() && gm->sim()->campaign_autoresolve_disabled();
    };
    cm_->decide = [this](const galactic::ConflictInfo& c) {
        return cm_->autoresolve_locked(c) ? galactic::BattleChoice::Fight : cm_->config().human_choice;
    };
#ifdef ALAMO_SIM_HAVE_STORY
    // mcx6 t03 (legacy docs/re/STORY.md §5 "Battle composition"): the space decide state of a conflict the local player takes part in
    // records the orbit's Ship_Class lists for WIN/LOSE_BATTLES (retail 0x2b92e0 -> 0x449f10).
    cm_->on_space_decide = [this](const galactic::ConflictInfo& c) {
        if (StorySession* s = host_->story()) s->record_battle_composition(c.planet);
    };
#endif
    // BT §2.1 random map picker (CU8F_T03_T05_RE §1.3): installed always, so the planet's stored pick is written
    // back as retail does; without a table (no source, no list) every pick is "".
    cm_->pick_map = [this](bool space, int32_t terrain, int32_t faction, int32_t base_level, const std::string& preferred) {
        if (opt_.map_candidate_source) {  // [port] built on the first pick (campaign_battles.hpp map_candidate_source)
            if (opt_.map_candidates.empty()) opt_.map_candidates = opt_.map_candidate_source();
            opt_.map_candidate_source = nullptr;
        }
        return pick_random_map(opt_.map_candidates, space, terrain, faction, base_level, preferred);
    };
    // --- end battle host ---
    host_->set_after_mode_update([this](SimHost& h) { hook(h); });
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    host_->set_before_commands([this](SimHost& h) {  // the AI lane's batches due this frame
        if (ai_) ai_->apply_lane_batch(h.frame());
    });
#endif
    register_crcs(host_->crc_registry());  // the CRC chunks, in registration order
    // S10-int: ability commands (40 / 43 / 57 / 58) of the running battle at the command phase.
    host_->set_tactical_command_hook([this](SimHost& h, uint8_t player, const commands::EventData& ev) {
        TacticalMode* tm = h.tactical();
        if (!battle_ || !tm || pending_) return commands::RejectReason::Unhandled;
        return battle_->handle_command(*tm, player, ev, h.random().synced());
    });
    // q6 (COMMANDS §2.4.1): Select All in the running battle: TEAM members, garrisoned units and a retreating side are
    // skipped (TacticalBattle::select_all_entry), a container brings its members; only objects whose selection flag is
    // set (Set_Selectable, the tactical bridge's script state: unset = selectable) enter.
    host_->set_select_all_hook([this](SimHost& h, uint8_t, objects::ObjectHandle o, std::vector<objects::ObjectId>& members) {
        TacticalMode* tm = h.tactical();
        if (!battle_ || !tm || pending_) return true;
        const objects::ObjectStore& st = tm->primary();
        auto flag = [this](objects::ObjectId id) {
#ifdef ALAMO_SIM_HAVE_STORY
            const lua::ScriptObjectState* s = story_bridge_ ? story_bridge_->find_state(id) : nullptr;
            return !s || s->selectable != 0;
#else
            (void)this;
            (void)id;
            return true;
#endif
        };
        const objects::ObjectId id = st.id(o);
        if (!flag(id) || !battle_->select_all_entry(id, st.owner(o), members)) return false;
        members.erase(std::remove_if(members.begin(), members.end(), [&](objects::ObjectId m) { return !flag(m); }), members.end());
        return true;
    });
    // Int-final: galactic SpecialAbility commands GalacticSim leaves unhandled (kind 6 = the corruption choice).
    host_->set_galactic_command_hook([this](SimHost&, uint8_t player, const commands::EventData& ev) {
        if (ev.type() == commands::EventType::ResumeGame) return resume_game(player, ev);  // battle host: TACTICAL_GAPS §4.11
        return corruption_command(player, ev);
    });
    register_session_chunks();  // N1: the conflict manager and the between-battle state (named)
    return true;
}

// --- N1 save / load (owner: n1-host; stage 2 n2-host; campaign_battles.hpp) ---
namespace {
constexpr uint32_t kBattlesSaveVersion = 6;  // 2: + the battle in flight (stage 2); 3: + the linked-battle state;
                                             // 4: the pad records moved to the planets (galactic save v2, q6);
                                             // 5: + the battle in flight's story_map flag (#51 t04);
                                             // 6: + a running battle's pad record types at its start (#916)
constexpr uint32_t kBattleLevelVersion = 1;
// limit: guard save decode: counts, refuses
constexpr uint32_t kMaxBattlesCount = 1u << 24;

uint32_t read_count(ByteReader& r) {
    const uint32_t n = r.u32();
    if (n > kMaxBattlesCount) r.fail();
    return r.ok() ? n : 0;
}

// The battle request (both directions, save_io.hpp).
template <class Ar, class Req>
void request_io(Ar& a, Req& q) {
    a(q.info.kind, q.info.planet, q.info.attacker, q.info.defender, q.info.units, q.info.map);
    a(q.map, q.base_level);
    a.seq(q.forces, [](auto& x, auto& f) { x(f.player, f.start, f.reserve); });
    a(q.starbase, q.structures, q.land_base_destruction_forces_retreat, q.space_station_destruction_forces_retreat);
}

bool load_battle_map(const CampaignBattles::MapLoader& loader, const galactic::BattleRequest& r, terrain::MapData& map) {
    return loader && loader(r.map, map) && map.is_space() == (r.info.kind == galactic::ConflictKind::Space);
}
}  // namespace

std::string CampaignBattles::save_blocker() const {
    // Stage 2: running and pending battles save; a battle that is already over leaves the stack at the next hook.
    if (battle_ && battle_->finished()) return "the battle has ended (the tactical mode is popped at the next tick)";
    if (ar_requested_) return "the battle was stopped for auto-resolve (resolved at the next tick)";
    return {};
}

void CampaignBattles::write_state(ByteWriter& w) const {
    auto write_mission = [&w](const CorruptionMission& m) {
        w.u32(static_cast<uint32_t>(m.planet)).i32(m.player).u8(static_cast<uint8_t>(m.type)).u8(static_cast<uint8_t>(m.kind)).str(m.plots);
    };
    w.u32(kBattlesSaveVersion);
    w.u32(fought_).boolean(fog_active_).boolean(fog_render_).boolean(ar_requested_).boolean(direct_);
    w.u8(static_cast<uint8_t>(last_corruption_));
    w.u32(static_cast<uint32_t>(log_.size()));
    for (const std::string& l : log_) w.str(l);
    w.u32(static_cast<uint32_t>(corruption_queued_.size()));
    for (const CorruptionMission& m : corruption_queued_) write_mission(m);
    write_mission(corruption_active_);
#ifdef ALAMO_SIM_HAVE_STORY
    w.boolean(true).u64(static_cast<uint64_t>(story_linked_));
#else
    w.boolean(false);
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    w.u32(static_cast<uint32_t>(ai_log_.size()));
    for (const std::string& l : ai_log_) w.str(l);
#else
    w.u32(0);
#endif
    // v2: the battle in flight (its request; a running battle's own state is in the battle chunks).
    const uint8_t flight = static_cast<uint8_t>(battle_ ? 2 : pending_ ? 1 : 0);
    w.u8(flight);
    if (flight != 0) {
        save_io::Out o(w);
        request_io(o, pending_req_);
        o(pending_req_.linked);   // v3
        o(pending_req_.sandbox);  // v4
        o(pending_req_.story_map);  // v5: a pending linked battle keeps its SET_TACTICAL_MAP Mission load screen
    }
    if (flight == 2) {  // v6 (#916): the record types the running battle's setup added (its rebuild adds the same)
        const std::vector<uint32_t>& pad_types = battle_->pad_start_types();
        w.u32(static_cast<uint32_t>(pad_types.size()));
        for (const uint32_t t : pad_types) w.u32(t);
    }
    write_linked(w);  // v3
}

bool CampaignBattles::read_state(ByteReader& r) {
    auto read_mission = [&r](CorruptionMission& m) {
        m.planet = static_cast<PlanetIndex>(r.u32());
        m.player = r.i32();
        m.type = static_cast<int8_t>(r.u8());
        const uint8_t kind = r.u8();
        if (kind != static_cast<uint8_t>(galactic::ConflictKind::Land) && kind != static_cast<uint8_t>(galactic::ConflictKind::Space))
            r.fail();
        m.kind = static_cast<galactic::ConflictKind>(kind);
        m.plots = r.str();
    };
    if (!save_version_current("battles", r.u32(), {kBattlesSaveVersion})) return false;
    const uint32_t fought = r.u32();
    const bool fog_active = r.boolean(), fog_render = r.boolean(), ar_requested = r.boolean(), direct = r.boolean();
    const uint8_t last = r.u8();
    if (last > static_cast<uint8_t>(CorruptionStart::MissionQueued)) r.fail();
    std::vector<std::string> log(read_count(r));
    for (std::string& l : log) l = r.str();
    std::vector<CorruptionMission> queued(read_count(r));
    for (CorruptionMission& m : queued) read_mission(m);
    CorruptionMission active;
    read_mission(active);
    const bool has_story = r.boolean();
#ifdef ALAMO_SIM_HAVE_STORY
    if (!has_story) return false;
    const uint64_t linked = r.u64();
#else
    if (has_story) return false;
#endif
    std::vector<std::string> ai_log(read_count(r));
    for (std::string& l : ai_log) l = r.str();
    const uint8_t flight = r.u8();
    galactic::BattleRequest req;
    if (flight != 0) {
        save_io::In in(r);
        request_io(in, req);
        in(req.linked);
        in(req.sandbox);
        in(req.story_map);
    }
    std::vector<uint32_t> pad_types(flight == 2 ? read_count(r) : 0u);  // #916: a running battle's pad record types at its start
    for (uint32_t& t : pad_types) t = objects::read_type_index(r);  // #144: through the active remap
    LinkedState linked_state;
    read_linked(r, linked_state);
    if (!r.ok() || !r.done() || flight > 2) return false;
    // The battle in flight. Running: without a battle (load pass 1) the request is staged for rebuild(); with one (pass 2,
    // after the rebuild) it must be the saved battle. Pending: the map is loaded again (the battle is pushed at the next hook).
    if (flight == 2 && battle_ &&
        (req.info.kind != pending_req_.info.kind || req.info.planet != pending_req_.info.planet || req.map != pending_req_.map))
        return false;
    if (flight == 2 && battle_ && pad_types != battle_->pad_start_types()) return false;  // #916: rebuilt from them
    if (flight != 2 && battle_) return false;  // a running battle the save does not have
    terrain::MapData map;
    if (flight == 1 && !load_battle_map(loader_, req, map)) return false;
    fought_ = fought;
    fog_active_ = fog_active;
    fog_render_ = fog_render;
    ar_requested_ = ar_requested;
    direct_ = direct;
    last_corruption_ = static_cast<CorruptionStart>(last);
    log_ = std::move(log);

    corruption_queued_ = std::move(queued);
    corruption_active_ = std::move(active);
    lk_ = std::move(linked_state);
#ifdef ALAMO_SIM_HAVE_STORY
    story_linked_ = static_cast<size_t>(linked);
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    ai_log_ = std::move(ai_log);
#endif
    resume_.reset();
    resume_pad_types_.clear();
    if (flight == 2 && !battle_) {
        resume_ = std::make_unique<galactic::BattleRequest>(std::move(req));
        resume_pad_types_ = std::move(pad_types);
    }
    if (flight == 1) {
        pending_req_ = std::move(req);
        pending_map_ = std::move(map);
    }
    if (!battle_) pending_ = flight == 1;
    return true;  // a running battle's pad persistence / structure memory: relinked in its finalize step (#952)
}

// SaveParticipant::rebuild of "battles" (load, between the passes): the save's running battle, started exactly as hook()
// starts a battle (push_battle); pass 2 then replaces its state.
std::string CampaignBattles::rebuild() {
    if (!resume_) return {};
    galactic::BattleRequest req = std::move(*resume_);
    resume_.reset();
    if (battle_ || pending_) return "a battle is already running";
    if (!opt_.tactical) return "tactical battles are off in this session";
    terrain::MapData map;
    if (!load_battle_map(loader_, req, map)) return "map " + req.map + " did not load as the saved battle's map";
    pending_req_ = std::move(req);
    pending_map_ = std::move(map);
    rebuilding_ = true;  // §9.4: a loaded battle keeps its saved objects (no recreate at its setup)
    push_battle(*host_);
    rebuilding_ = false;
    return battle_ ? std::string() : std::string("the battle did not start");
}

void CampaignBattles::register_battle_chunks() {
    remove_battle_chunks();
    if (!battle_) return;
    using Part = TacticalBattle::SavePart;
    SaveParticipant ty;  // q6 t28 integration: first, so the module parts meet the script-extended tables
    ty.name = "battle.types";
    ty.write = [this](ByteWriter& w) {
        if (battle_) battle_->write_types(w);
    };
    ty.read = [this](ByteReader& r) { return battle_ && battle_->read_types(r); };
    host_->add_save_participant(std::move(ty));
    for (const Part p : {Part::Movement, Part::Combat, Part::Abilities, Part::Garrison, Part::Hangar, Part::Fog, Part::Damage}) {
        SaveParticipant sp;
        sp.name = TacticalBattle::save_part_name(p);
        sp.write = [this, p](ByteWriter& w) {
            if (battle_) battle_->write_part(p, w);
        };
        sp.read = [this, p](ByteReader& r) { return battle_ && battle_->read_part(p, r); };
        host_->add_save_participant(std::move(sp));
    }
    SaveParticipant st;  // after the module parts
    st.name = TacticalBattle::save_part_name(Part::State);
    st.write = [this](ByteWriter& w) {
        if (!battle_) return;
        put_section(w, [this](ByteWriter& sub) { battle_->write_part(Part::State, sub); });
        put_section(w, [this](ByteWriter& sub) { write_battle_level(sub); });
    };
    st.read = [this](ByteReader& r) {
        return battle_ && get_section(r, [this](ByteReader& sub) { return battle_->read_part(Part::State, sub); }) &&
               get_section(r, [this](ByteReader& sub) { return read_battle_level(sub); }) && r.done();
    };
    st.finalize = [this] {  // #951: once, after every chunk of the load (the rebuild registered it before pass 2)
        if (!battle_) return;
        if (pending_req_.info.planet != kInvalidPlanet) {
            // #952: the galactic read replaced the planet rows; the battle's pad persistence list is relinked (as
            // push_battle links it; no recreate: the battle was set up already), and the structure marker memory (read
            // only).
            GalacticMode* gm = host_->galactic_mode();
            battle_->set_pad_persistence(gm && gm->sim() ? gm->sim()->built_objects(pending_req_.info.planet) : nullptr, false);
            battle_->set_structure_memory(gm ? gm->sim() : nullptr, false);
        }
        battle_->finalize_load();
    };
    host_->add_save_participant(std::move(st));
    if (battle_->fleet_groups_enabled()) {  // [port] fleet groups: only with the switch on (no chunk otherwise)
        SaveParticipant fg;
        fg.name = "battle.fleet_groups";
        fg.write = [this](ByteWriter& w) {
            if (battle_) battle_->write_fleet_groups(w);
        };
        fg.read = [this](ByteReader& r) { return battle_ && battle_->read_fleet_groups(r) && r.done(); };
        host_->add_save_participant(std::move(fg));
    }
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (ai_) {
        SaveParticipant ap;
        ap.name = "battle.ai";
        ap.write = [this](ByteWriter& w) {
            if (ai_) {
                ai_->lane_sync();  // the AI lane's running job collected first
                ai_->write(w);
            }
        };
        ap.read = [this](ByteReader& r) { return ai_ && ai_->read(r); };
        host_->add_save_participant(std::move(ap));
    }
#endif
}

void CampaignBattles::remove_battle_chunks() {
    for (uint8_t p = 0; p < static_cast<uint8_t>(TacticalBattle::SavePart::Count); ++p)
        host_->remove_save_participant(TacticalBattle::save_part_name(static_cast<TacticalBattle::SavePart>(p)));
    host_->remove_save_participant("battle.ai");
    host_->remove_save_participant("battle.types");
    host_->remove_save_participant("battle.fleet_groups");
}

// battle.state, second section: this object's battle-level state.
void CampaignBattles::write_battle_level(ByteWriter& w) const {
    w.u32(kBattleLevelVersion);
    save_io::Out o(w);
    (void)o;  // unused without engine/ai and the story
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    w.boolean(true);
    o.seq(credits_, [](auto& x, auto& c) { x(c.player, c.state.active, c.state.saved, c.state.released); });
#else
    w.boolean(false);
#endif
    w.u64(static_cast<uint64_t>(upgrades_seen_));
#ifdef ALAMO_SIM_HAVE_STORY
    w.boolean(true);
    w.boolean(story_bridge_ != nullptr);
    if (story_bridge_) put_section(w, [this](ByteWriter& sub) { write_system(*story_bridge_, sub); });
    put_section(w, [this](ByteWriter& sub) { write_system(story_transports_, sub); });
    o(story_motion_, story_base_ids_);
#ifdef ALAMO_LUA_HAVE_FOG
    w.boolean(true).u32(story_fog_.epoch);
    put_section(w, [this](ByteWriter& sub) { write_system(story_fog_.cells, sub); });
#else
    w.boolean(false);
#endif
#else
    w.boolean(false);
#endif
}

bool CampaignBattles::read_battle_level(ByteReader& r) {
    if (r.u32() != kBattleLevelVersion || !r.ok() || !battle_) return false;
    save_io::In in(r);
    (void)in;
    const bool has_credits = r.boolean();
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    if (!has_credits) return false;
    std::vector<CreditTransfer> credits;
    in.seq(credits, [](auto& x, auto& c) { x(c.player, c.state.active, c.state.saved, c.state.released); });
#else
    if (has_credits) return false;
#endif
    const uint64_t upgrades = r.u64();
    const bool has_story = r.boolean();
    if (!r.ok()) return false;
#ifdef ALAMO_SIM_HAVE_STORY
    if (!has_story) return false;
    const bool has_bridge = r.boolean();
    if (!r.ok() || has_bridge != (story_bridge_ != nullptr)) return false;
    const std::span<const uint8_t> bridge = has_bridge ? r.raw(r.u32()) : std::span<const uint8_t>{};
    const std::span<const uint8_t> transports = r.raw(r.u32());
    std::map<objects::ObjectId, uint8_t> motion;
    std::vector<objects::ObjectId> base_ids;
    in(motion, base_ids);
    const bool has_fog = r.boolean();
#ifdef ALAMO_LUA_HAVE_FOG
    if (!has_fog) return false;
    const uint32_t epoch = r.u32();
    const std::span<const uint8_t> cells = r.raw(r.u32());
#else
    if (has_fog) return false;
#endif
    if (!r.ok() || !r.done() || upgrades > battle_->station_upgrades().size()) return false;
    lua::CinematicTransports tr;
    {
        ByteReader tr_r(transports);
        if (!read_system(tr, tr_r) || !tr_r.done()) return false;
    }
#ifdef ALAMO_LUA_HAVE_FOG
    lua::FogScriptCells fc;
    {
        ByteReader fc_r(cells);
        if (!read_system(fc, fc_r) || !fc_r.done()) return false;
    }
#endif
    if (story_bridge_) {  // read in place: the tactical story VMs hold this bridge
        ByteReader br(bridge);
        if (!read_system(*story_bridge_, br) || !br.done()) return false;
    }
    story_transports_ = std::move(tr);
    story_motion_ = std::move(motion);
    story_base_ids_ = std::move(base_ids);
#ifdef ALAMO_LUA_HAVE_FOG
    // No FogScriptCells::recount: the snapshots' counts are in the fog grids battle.fog loaded (fog_of_war.hpp N1 stage 2).
    story_fog_.epoch = epoch;
    story_fog_.cells = std::move(fc);
#endif
#else
    if (has_story || !r.done() || upgrades > battle_->station_upgrades().size()) return false;
#endif
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    credits_ = std::move(credits);
#endif
    upgrades_seen_ = static_cast<size_t>(upgrades);
    return true;
}
// --- end N1 ---

// --- battle host (BT pass): campaign_battles.hpp ConflictGate / resume_game / pick_random_map ---
commands::RejectReason CampaignBattles::resume_game(uint8_t player, const commands::EventData& ev) {
    // ResumeGame (51) execute 0x4ae0d0 -> 0x28c7e0: galactic, conflict waiting in the vote / pending choice (state 0): bit 0
    // -> fight (state 3), bit 1 -> auto-resolve with the force flag (0x29c020, state 6). [port] single player takes the MP
    // rule (the retail SP dialog calls 0x28c7e0 directly, not through the command stream); other states: NotAllowed.
    (void)player;
    if (lk_.banner_up) return linked_begin() ? commands::RejectReason::None : commands::RejectReason::NotAllowed;  // P13
    if (!cm_ || cm_->state() != galactic::ConflictState::Vote) return commands::RejectReason::NotAllowed;
    cm_->choose(ev.u("flag") != 0 ? galactic::BattleChoice::AutoResolve : galactic::BattleChoice::Fight);
    return commands::RejectReason::None;
}

std::string pick_random_map(const std::vector<CampaignBattleOptions::MapCandidate>& candidates, bool space, int32_t terrain,
                            int32_t faction, int32_t base_level, std::string_view preferred) {
    // CU8F_T03_T05_RE §1.3: the campaign's filter, table order; the scan stops after the preferred name.
    const int32_t map_type = space ? 2 : 1;
    const uint32_t tq = static_cast<uint32_t>(terrain);
    const bool not_terrain = (tq & 0x80000000u) != 0;  // query bit 31: "not this terrain" (0xffffffff = any)
    const uint32_t tv = tq & 0x7FFFFFFFu;
    std::vector<const CampaignBattleOptions::MapCandidate*> m;
    for (const CampaignBattleOptions::MapCandidate& c : candidates) {
        if (c.map_type != map_type) continue;
        if ((static_cast<uint32_t>(c.terrain) == (not_terrain ? tv : tq)) == not_terrain) continue;
        if (faction != -1 && c.faction != faction) continue;
        if (base_level > c.max_base_level || c.players < 2 || c.custom != 0) continue;
        m.push_back(&c);
        if (!preferred.empty() && c.name == preferred) break;
    }
    if (m.empty()) return {};
    if (m.size() == 1) return m.front()->name;  // retail: no draw for n = 1
    uint32_t h = 2166136261u;  // [port] FNV-1a seed of the local generator (campaign_battles.hpp)
    const auto mix = [&h](uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            h ^= (v >> (8 * i)) & 0xFFu;
            h *= 16777619u;
        }
    };
    for (const int32_t v : {space ? 1 : 0, terrain, faction, base_level}) mix(static_cast<uint32_t>(v));
    for (const char ch : preferred) mix(static_cast<uint8_t>(ch));
    mix(static_cast<uint32_t>(m.size()));
    SimRng rng(h);
    return m[static_cast<size_t>(rng.range_int(0, static_cast<int32_t>(m.size()) - 1))]->name;
}

bool read_map_candidate(std::span<const uint8_t> ted, std::string name, CampaignBattleOptions::MapCandidate& out) {
    terrain::ParseOptions opt;
    opt.environments_only = true;  // chunk 0 (plus the environment set); a malformed later chunk leaves chunk 0 usable
    terrain::MapData md;
    terrain::parse_ted(ted, md, nullptr, opt);
    if (!md.info.present) return false;
    const std::vector<terrain::RawMini>& raw = md.info.raw;
    const auto u32_or = [&raw](uint8_t id, uint32_t value, uint32_t fallback) { return terrain::find_mini(raw, id) ? value : fallback; };
    out = CampaignBattleOptions::MapCandidate{};
    out.name = std::move(name);
    // §1.2 defaults for an absent mini: type -1, terrain 0, faction 0, players 1, max base level 1, custom 0.
    out.map_type = static_cast<int32_t>(u32_or(0x01, md.info.map_type, 0xFFFFFFFFu));
    out.players = static_cast<int32_t>(u32_or(0x02, md.info.counts[0], 1));
    out.max_base_level = static_cast<int32_t>(u32_or(0x03, md.info.counts[1], 1));
    out.faction = static_cast<int32_t>(u32_or(0x05, md.info.counts[3], 0));
    out.terrain = static_cast<int32_t>(u32_or(0x06, md.info.counts[4], 0));
    out.custom = md.info.flag_0b;  // 0 when absent
    return true;
}

std::vector<CampaignBattleOptions::MapCandidate> build_map_candidates(const FileProvider& files, const MapLister& list) {
    std::vector<CampaignBattleOptions::MapCandidate> out;
    if (!list) return out;
    std::vector<uint8_t> bytes;
    const auto add = [&](const std::string& path, bool custom_list) {
        for (const CampaignBattleOptions::MapCandidate& c : out)
            if (c.name == path) return;  // 0x47c8b0: a name already in the table is skipped
        bytes.clear();
        CampaignBattleOptions::MapCandidate c;
        if (!files.read(path, bytes) || !read_map_candidate(bytes, path, c)) return;
        if (custom_list && c.custom != 1) return;  // list B keeps custom maps only
        out.push_back(std::move(c));
    };
    for (const std::string& p : list("Data\\Art\\Maps\\*.TED", false)) add(p, false);    // list A
    for (const std::string& p : list("Data\\CustomMaps\\*.TED", false)) add(p, true);   // list B: CustomMaps
    for (const std::string& p : list("Data\\Art\\Maps\\*.TED", true)) add(p, true);     // list B: the mod paths
    return out;
}

std::function<std::vector<CampaignBattleOptions::MapCandidate>()> map_candidate_source(const FileProvider& files, MapLister list) {
    const FileProvider* f = &files;
    return [f, l = std::move(list)] { return build_map_candidates(*f, l); };
}
// --- end battle host ---

// --- Int-final: the human corruption command (campaign_battles.hpp corruption_command) ---
commands::EventData corruption_command(uint32_t defiler_id, uint32_t planet_id, int8_t type) {
    uint8_t b[9];
    for (int i = 0; i < 4; ++i) {
        b[i] = static_cast<uint8_t>(defiler_id >> (8 * i));
        b[4 + i] = static_cast<uint8_t>(planet_id >> (8 * i));
    }
    b[8] = static_cast<uint8_t>(type);
    commands::EventData e(commands::EventType::SpecialAbility);
    e.set("kind", kSpecialAbilityCorrupt).set_bytes("data", std::span<const uint8_t>(b, sizeof b));
    return e;
}

bool read_corruption_command(const commands::EventData& ev, uint32_t& defiler_id, uint32_t& planet_id, int8_t& type) {
    if (ev.type() != commands::EventType::SpecialAbility || ev.u("kind") != kSpecialAbilityCorrupt) return false;
    const std::span<const uint8_t> b = ev.bytes_view("data");
    if (b.size() != 9) return false;
    defiler_id = planet_id = 0;
    for (int i = 0; i < 4; ++i) {
        defiler_id |= static_cast<uint32_t>(b[static_cast<size_t>(i)]) << (8 * i);
        planet_id |= static_cast<uint32_t>(b[static_cast<size_t>(4 + i)]) << (8 * i);
    }
    type = static_cast<int8_t>(b[8]);
    return true;
}

commands::RejectReason CampaignBattles::corruption_command(uint8_t player, const commands::EventData& ev) {
    uint32_t defiler = 0, planet_id = 0;
    int8_t type = -1;
    if (!read_corruption_command(ev, defiler, planet_id, type)) return commands::RejectReason::Unhandled;
    GalacticMode* g = host_->galactic_mode();
    if (!g || !g->sim()) return commands::RejectReason::NotAllowed;
    const galactic::GalacticSim& gs = *g->sim();
    const objects::ObjectStore& st = gs.store();
    const objects::ObjectHandle dh = defiler <= 0x7FFFFFFFu ? st.find(static_cast<objects::ObjectId>(defiler)) : objects::ObjectHandle{};
    if (!st.alive(dh) || st.owner(dh) != static_cast<int32_t>(player)) return commands::RejectReason::InvalidUnit;  // §4.5 step 1
    PlanetIndex planet = kInvalidPlanet;
    for (size_t i = 0; i < gs.planets().size(); ++i)
        if (st.exists(gs.planets()[i].object) && static_cast<uint32_t>(st.id(gs.planets()[i].object)) == planet_id) planet = static_cast<PlanetIndex>(i);
    if (planet == kInvalidPlanet) return commands::RejectReason::InvalidTarget;
    last_corruption_ = start_corruption(planet, static_cast<int32_t>(player), type);
    // P4 sim: the defiler departs on both executor paths (P4_SIM_SYSTEMS §5.5): respawn at the planet after
    // Default_Hero_Respawn_Time, despawn now.
    if (last_corruption_ != CorruptionStart::Refused) g->sim()->hero_depart(dh, planet, 0.0f);
    return last_corruption_ == CorruptionStart::Refused ? commands::RejectReason::NotAllowed : commands::RejectReason::None;
}
// --- end Int-final ---

void CampaignBattles::push_battle(SimHost& host) {
    // Start_Game(1|2): push the tactical mode over the galaxy (no RNG reseed), spawn the battle.
    pending_ = false;
    const ModeKind kind = pending_req_.info.kind == galactic::ConflictKind::Space ? ModeKind::Space : ModeKind::Land;
    GameMode& m = host.start_game(kind);
    GalacticMode* g = host.galactic_mode();
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    // Land campaign battle: AI credits swapped for the tactical budget (A1 tactical_credits.hpp).
    credits_.clear();
    std::vector<int32_t> budget_players{pending_req_.info.defender, pending_req_.info.attacker};
    if (direct_)  // a skirmish map battle's slots 2..
        for (size_t s = 2; s < opt_.battle.skirmish_slots.size(); ++s) budget_players.push_back(opt_.battle.skirmish_slots[s].player);
    if (kind == ModeKind::Land && opt_.tactical_budget)
        for (int32_t p : budget_players) {
            galactic::econ::CreditAccount* acct = g->sim()->credit_account(p);
            if (!acct) continue;
            CreditTransfer ct;
            ct.player = p;
            ai::tactical::begin_land_battle_credits(opt_.tactical_budget(p), *acct, true, g->sim()->players()[static_cast<size_t>(p)].human, ct.state);
            if (ct.state.active) credits_.push_back(ct);
        }
#endif
    BattleConfig bc = opt_.battle;
    bc.map_battle = direct_;  // start_map_battle: no branched-map discard
    bc.session_seed = host.session_seed();  // the services' counter-based streams
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (opt_.tactical_ai) bc.order_interval = bc.reinforce_interval = 0;  // A1: the tactical AI orders and reinforces
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    ai_prebuild(host, m, kind == ModeKind::Space);  // #109: start plan VMs immediately, before TacticalBattle ctor and setup
#endif
    battle_ = std::make_unique<TacticalBattle>(*catalog_, *g->sim(), *rules_, pending_req_, bc, host.parallel_for());
    upgrades_seen_ = 0;
    battle_->set_animation(opt_.animation);  // S10-int (null: no sim-owned animation)
    battle_->set_clone_models(opt_.clone_models);  // refixf t04 (null: the battle's own, from the catalog files)
    // #109: the setup's jobs (a land map's grid and stamps, the map's animation models). Critical: they are waited for
    // within the setup, ahead of the plan prebuild's Ai jobs, which ai_begin waits for later.
    battle_->set_background(jobs::make_background_start(host.jobs(), jobs::Priority::Critical));
    battle_->set_retreat_increments(opt_.retreat_increment_frames);  // L1 systems
    battle_->set_retreat_flight_increments(opt_.retreat_flight_increments);  // L1 systems
    battle_->set_l1_constants(opt_.l1_constants);  // L1 systems
    battle_->set_weather_data(opt_.weather);       // L1 systems
    battle_->set_hero_clash_data(opt_.hero_clash);  // s78n t06
    battle_->set_l1_factions(opt_.l1_factions);    // L1 systems
    battle_->enable_fleet_groups(opt_.fleet_groups);  // [port] fleet groups (off by default)
#ifdef ALAMO_SIM_HAVE_STORY
    // the story's per-player switches (DISABLE_RETREAT / DISABLE_REINFORCEMENTS) are in place before the battle's first
    // update, as in a run that kept them from the previous tick (the battle itself does not save them; a load rebuilds it here).
    if (StorySession* st = host.story()) story_sync_switches(*st);
#endif
    battle_->set_arrival_hold([this] { return lk_.presentation.hyperspace_hold; });  // story t12 (P9 == 2)
    // AI_GALACTIC_TOKENS §9.4: the battle planet's persisted built objects (the battle applies the gate: not in a skirmish,
    // not the sandbox battle). A battle rebuilt by a save load does not recreate them (the save has the battle's objects).
    if (pending_req_.info.planet != kInvalidPlanet)
        battle_->set_pad_persistence(g->sim()->built_objects(pending_req_.info.planet), !rebuilding_);
    // #916: a rebuilt battle adds the saved battle's start record types to its tables, not the planet's records now (a
    // build or a sale during the saved battle changed them)
    if (rebuilding_) battle_->set_pad_start_types(std::move(resume_pad_types_));
    resume_pad_types_.clear();
    // #459: the battle planet's persistent upgrade objects (the battle applies the campaign gate).
    if (const PlanetIndex up = pending_req_.info.planet; up != kInvalidPlanet) {
        galactic::GalacticSim* gs = g->sim();
        battle_->set_upgrade_tracking([gs, up](bool add, int32_t owner, uint32_t type) {
            if (add) (void)gs->add_upgrade_object(up, owner, type);
            else (void)gs->remove_upgrade_object(up, owner, type);
        });
    }
    // map1 t06 (REMAINING_GAPS 3.2 step 4): the galactic structure marker memory (pass 1 reads it, the placement updates it;
    // a battle rebuilt by a save load reads it only).
    battle_->set_structure_memory(g->sim(), !rebuilding_);
    // galab t03 (GALAB_ABILITIES_RE §4.3, 0x2a1eb0 -> 0x2afc10): the battle players' planet-bonus upgrades (attacker's list,
    // then defender's), each kept only when its type is affiliated with the player's faction (0x3751a0). A battle rebuilt
    // by a save load gets the types (its tables must match the saved ones) but spawns nothing (its objects are in the save).
    {
        const galactic::GalacticSim& gs = *g->sim();
        const objects::GameObjectTypes& types = catalog_->types();
        const auto affiliated = [&](int32_t p, uint32_t t) {  // 0x3751a0: the type lists the player's faction
            if (p < 0 || static_cast<size_t>(p) >= gs.players().size() || t >= types.size()) return false;
            const uint32_t f = gs.players()[static_cast<size_t>(p)].faction;
            if (f >= gs.rules().factions.size()) return false;
            const std::string& fname = gs.rules().factions[f].name;
            for (const uint32_t fi : types.factions(static_cast<objects::TypeIndex>(t)))
                if (fi < types.faction_names().size() && ascii_iequals(types.faction_names()[fi], fname)) return true;
            return false;
        };
        std::vector<std::pair<int32_t, uint32_t>> ups;
        for (const int32_t p : {pending_req_.info.attacker, pending_req_.info.defender})
            for (const uint32_t t : gs.player_upgrades(p, kind == ModeKind::Space))
                if (affiliated(p, t)) ups.push_back({p, t});
        battle_->set_galactic_upgrades(std::move(ups), !rebuilding_);
        // #68 (0x2a1eb0 after the 0x2afc10 calls [H]): then, player by player, each type of the player's per-planet list
        // for the battle planet (0x281620 / 0x281760, list order) that is affiliated with the player's faction (0x3751a0)
        // and has DUMMY_UPGRADE (0x65) in the generic behaviours or the battle mode's (0x370320 with -1, then the mode).
        // [port] Retail walks every galactic player; the port spawns for the two battle players only, in ascending player
        // index, as the pad persistence does: a third player has no place in the port's battle. #542: the other players'
        // types (same filter, player order) go to the battle as absent upgrades, whose Bounty_On_Faction abilities count in
        // the kill bounty without an object (the Racketeering salvage of a non-fighting Underworld allied with a fighter).
        std::vector<std::pair<int32_t, uint32_t>> corrupt;
        const objects::BehaviorTypeId dummy = objects::behavior_type_id("DUMMY_UPGRADE");
        const objects::BehaviorSet mode_set = kind == ModeKind::Space ? objects::BehaviorSet::Space : objects::BehaviorSet::Land;
        const PlanetIndex planet = pending_req_.info.planet;
        const int32_t lo = std::min(pending_req_.info.attacker, pending_req_.info.defender);
        const int32_t hi = std::max(pending_req_.info.attacker, pending_req_.info.defender);
        std::vector<std::pair<int32_t, uint32_t>> absent;
        for (int32_t p = 0; planet != kInvalidPlanet && p < static_cast<int32_t>(gs.players().size()); ++p) {
            for (const uint32_t t : gs.planet_upgrades(p, planet)) {
                if (!affiliated(p, t)) continue;
                const auto ti = static_cast<objects::TypeIndex>(t);
                if (dummy != objects::kNoBehavior &&
                    (types.has_behavior(ti, objects::BehaviorSet::Generic, dummy) || types.has_behavior(ti, mode_set, dummy)))
                    (p == lo || p == hi ? corrupt : absent).push_back({p, t});
            }
        }
        battle_->set_corruption_upgrades(std::move(corrupt));
        battle_->set_absent_upgrades(std::move(absent));
    }
    {  // battle host: TacticalBuild charges / TacticalSell refunds spend the galactic account.
        // #222 (legacy docs/re/A2K_T10_CREDIT_NOTIFY_RE.md): the second add hook is Add_Credits with the AI notify on
        // (the production cancel refund, the AI plan's escrow charge and refund: notify 1 in Q3 [H]). The first passes it
        // off: the build / enqueue charges and the failed-build credit-back are notify 0 in Q3 [H]; [port] the sell refund,
        // repair, bribe, income streams and cash points are not in Q3 (retail unknown) and keep it off, which only a
        // campaign battle's galactic AI budget could show (no parity metric reads it). The notify 0x4b0310 reaches only a
        // galactic mode on the mode stack (Q1 [H]): none under a skirmish or a map battle, though the port's skirmish
        // galaxy may run a galactic AI, so those pass it off too.
        galactic::GalacticSim* gsim = g->sim();
        const bool galactic_mode = !opt_.battle.skirmish && !direct_;
        auto make_add_hook = [gsim](bool notify) {
            return [gsim, notify](int32_t p, float d) {
                if (p >= 0 && static_cast<size_t>(p) < gsim->players().size()) gsim->add_credits(p, d, notify);
            };
        };
        battle_->set_credit_hooks(
            [gsim](int32_t p) { return p >= 0 && static_cast<size_t>(p) < gsim->players().size() ? gsim->credits(p) : 0.0f; },
            make_add_hook(false), make_add_hook(galactic_mode));
    }
    battle_->set_fog_globals(fog_active_, fog_render_);  // fog: the original's global flag survives battles
#if defined(ALAMO_SIM_HAVE_STORY) && defined(ALAMO_LUA_PLAYERS)
    // modc t18 (OBJECT_SCRIPTS §1.3): the map's objects attach their scripts while setup spawns them, and the attach runs
    // Base_Definitions at once - the shipped Demo_Attract_Controller.lua calls Find_Player there, as the players exist in
    // the original by then - so the store's player world is bound before the spawn (story_begin binds it again together
    // with the object bridge). Object-script sessions only (off for base FoC games: no golden moves).
    if (ObjectScriptHost* scripts = host.object_scripts()) {
        StorySession* s = host.story();
        scripts->set_player_world(m.primary(), s ? s->player_world() : host.object_script_players());
    }
#endif
#ifdef ALAMO_SIM_HAVE_STORY
    // modc t32 (OBJECT_SCRIPTS §1.2 / §1.3): retail attaches a map object's script inside Create_Object at map load, with
    // the game commands (abilities, Change_Owner, Spawn_Unit, ...) working on the mode's systems. The object bridge is
    // built once the battle's systems exist, just before the map objects spawn. Object-script sessions only.
    bridge_before_spawn_ = false;
    if (host.object_scripts()) {
        SimHost* hp = &host;
        GameMode* mp = &m;
        battle_->set_before_map_load([this, hp, mp] {
            bridge_before_spawn_ = true;  // set first: story_fog_begin stamps this battle's epoch (fought_ + 1 until setup ends)
            story_bridge_begin(*hp, *mp);
        });
    }
#endif
    if (!rebuilding_) battle_->apply_skirmish_start_credits();  // SKIRMISH_SETUP §2 step 3 (skirmish map battles)
    // #414 (Endor retail trace n=502->503 [H]): a standalone skirmish has no galactic mode in retail, so START_GAME
    // seeds the synced RNG immediately before map load; cancel the synthetic skirmish-galaxy scaffolding draws.
    if (!rebuilding_ && direct_ && opt_.battle.skirmish_map) host.random().seed_session(host.session_seed());
    battle_->setup(static_cast<TacticalMode&>(m), std::move(pending_map_), host.random().synced(), host.players(),
                   host.parallel_for(), host.frame());
    // #72 t01: a battle rebuilt by a save load is past its start, and its setup re-ran the station pick with the RNG at
    // its saved state (the marker can differ from the starbase's): the loaded view looks at the local units.
    if (rebuilding_) battle_->clear_start_camera_focus();
    pending_map_ = terrain::MapData{};
    ++fought_;
    corruption_push();  // S4: a corruption mission's battle (before the story attaches its plots)
#ifdef ALAMO_SIM_HAVE_STORY
    story_begin(host, m);  // L1/S4 wave 2a
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    ai_begin(host, m);  // A1 stage 2
    galactic_context_begin(kind);  // a1j t07
#endif
    register_battle_chunks();  // N1 stage 2: the running battle's save chunks
    host.scoring_mode_started(kind, pending_req_.map);  // Game_Mode_Starting_Event(Land / Space, map)
    // battle deaths -> Tactical_Unit_Destroyed_Event (the battle store's objects, before they leave it).
    objects::ObjectStore* bstore = &static_cast<TacticalMode&>(m).primary();
    battle_->set_scoring_death([hp = &host, bstore](objects::ObjectHandle h, int32_t killer) {
        hp->scoring_tactical_death(*bstore, h, killer);
    });
}

// q6 t09 (campaign_battles.hpp ar_log_seen_): Reset_Tactical_Stats once per auto-resolve, at its begin when it is seen
// running, else when its log entry appears.
void CampaignBattles::scoring_auto_resolve() {
    if (!cm_) return;
    const std::vector<galactic::ConflictLogEntry>& log = cm_->log();
    if (!ar_log_init_ || ar_log_seen_ > log.size()) {
        ar_log_seen_ = log.size();
        ar_log_init_ = true;
    }
    for (; ar_log_seen_ < log.size(); ++ar_log_seen_) {
        if (log[ar_log_seen_].how != 1) continue;
        if (ar_reset_sent_) ar_reset_sent_ = false;  // the one seen running ended
        else host_->scoring_reset_tactical_stats();
    }
    const galactic::ConflictState s = cm_->state();
    if ((s == galactic::ConflictState::AutoSetup || s == galactic::ConflictState::AutoRunning) && !ar_reset_sent_) {
        host_->scoring_reset_tactical_stats();
        ar_reset_sent_ = true;
    }
}

void CampaignBattles::hook(SimHost& host) {
    scoring_auto_resolve();  // q6 t09
#ifdef ALAMO_SIM_HAVE_STORY
    if (StorySession* s = host.story(); s && s != story_fog_session_) {  // fog follow-up: ENABLE_FOW story rewards
        s->set_enable_fow_hook([this](bool has_param, int32_t value) { story_fog_reward(has_param, value); });
        s->set_weather_objective_hook([this]() { return battle_ ? battle_->weather_objective_text() : std::string(); });  // #1347
        s->set_victory_hooks([this](bool has_param, int32_t value) { story_victory_enable(has_param, value); },  // story t09
                             [this](const std::string& faction, bool short_silent) { story_victory(faction, short_silent); });
        s->set_tactical_reward_hook([this](const std::string& type, const std::vector<std::string>& params) { story_tactical_reward(type, params); });
        s->set_raid_test([this](int32_t player, const std::vector<objects::ObjectHandle>& units) {  // Enter Param7
            return cm_->raid_force(player, units);
        });
        story_fog_session_ = s;
    }
    if (battle_) {
        if (StorySession* st = host.story()) story_sync_switches(*st);  // STY1 t06
    }
#endif
    if (pending_) {
        push_battle(host);
        return;
    }
#ifdef ALAMO_SIM_HAVE_STORY
    if (!battle_) {
        story_landings(host);  // the last-invade vector from this T9's human landings (before the rewards)
        story_linked(host);    // L1/S4 wave 2b: story-forced battles (LINK_TACTICAL records)
    }
#endif
    if (!battle_ && !pending_ && lk_.present) start_linked_record();  // a waiting record (0x28f590 again)
    if (pending_) {  // BT §2.9.3: a linked battle is pushed in the hook that started it (the hook after its reward)
        push_battle(host);
        return;
    }
    if (!battle_) corruption_prune();  // S4: corruption missions whose conflict was dropped
    if (!battle_ && cm_) {  // REMAINING_GAPS 6.4 [port]: a linked conflict that left the queues without a start (dropped by
                            // the validation / auto-resolved) releases the flag, else the galaxy would stay blocked
        GalacticMode* gm = host.galactic_mode();
        if (gm && gm->sim() && gm->sim()->linked_battle_pending() && !lk_.present && cm_->land_queue().empty() &&
            cm_->space_queue().empty() && cm_->state() == galactic::ConflictState::Idle)
            gm->sim()->clear_linked_battle();
    }
    if (!battle_) return;
    TacticalMode* tm = host.tactical();
    if (!tm) return;
    battle_->tick(*tm, host.random().synced(), host.parallel_for(), host.sim_time(), host.frame());
    for (const TacticalBattle::ProductionDone& d : battle_->records().production_done())  // signal 0x22
        host.scoring_tactical_production(d.type, d.player);
    // L1 systems (TSW_PLANET_DESTROY §4 steps 7-9): the TSW's state-9 frame destroys the galactic planet now, mid-battle
    // (the parent galaxy is mutated while the tactical mode runs); only with a parent conflict (not a map battle).
    if (const int32_t tsw_owner = battle_->records().tsw_kill_owner(); tsw_owner >= 0 && !direct_ && cm_) {
        GalacticMode* g = host.galactic_mode();
        const PlanetIndex planet = battle_->request().info.planet;
        bool leader = false;
        if (g && g->sim() && g->sim()->tsw_destroy_planet(planet, tsw_owner, &leader)) {
            if (leader) battle_->set_tsw_story_victory(tsw_owner);  // ends with 0x10 at the hold release (§6)
#ifdef ALAMO_SIM_HAVE_STORY
            if (StorySession* s = host.story()) s->planet_destroyed_in_battle(planet, tsw_owner, host.frame());
#endif
        }
    }
    // STATION_HANGARS_SOUND §1.2 step 6: selections and control groups follow an upgraded station (same tick).
    for (; upgrades_seen_ < battle_->station_upgrades().size(); ++upgrades_seen_)
        host.station_replaced(battle_->station_upgrades()[upgrades_seen_].old_station, battle_->station_upgrades()[upgrades_seen_].new_station);
#ifdef ALAMO_SIM_HAVE_STORY
    // S7 t15 A1: signal 0x29 for the story VMs' blocking Activate_Ability (the unit, and its team container).
    if (story_bridge_) {
        const objects::ObjectStore& st = tm->primary();
        for (const objects::ObjectId id : battle_->records().ability_finished_events()) {
            story_bridge_->ability_finished(id);
            const objects::ObjectHandle h = st.find(id);
            const objects::ObjectHandle team = st.exists(h) ? st.container(h) : objects::ObjectHandle{};
            if (team && st.id(team) != id) story_bridge_->ability_finished(st.id(team));
        }
    }
    story_feed(host);  // L1/S4 wave 2a: before the deaths leave the store (flushed at the next mode update)
#endif
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    ai_update();  // A1 stage 2: the AI players' T7 slot of this frame [port: end of T5.battles, T6 is a stub]
#endif
    if (!battle_->finished()) return;
    // Battle end (BT Â§3.1): result -> pop the tactical mode -> write-back to the parent galaxy, same tick.
    log_.push_back(battle_->summary());
    last_losses_ = battle_->unit_losses();
    galactic::BattleResult result = battle_->result();
    // --- P4 sim (owner: galactic agent): a battle stopped by auto_resolve_battle(): the galaxy resolves it from tactical
    // (BT §4.5) and its winner feeds the battle ends below; finish_battle is skipped.
    const bool auto_resolved = ar_requested_;
    ar_requested_ = false;
    if (auto_resolved) {
        scoring_auto_resolve();               // entries before this one are settled first
        host.scoring_reset_tactical_stats();  // the HUD auto-resolve begins inside resolve_battle
        ar_reset_sent_ = true;                // its log entry consumes it
        result.winner = cm_->resolve_battle(result, [this](int32_t owner, uint32_t type) {
            last_losses_.push_back({owner, type, type, false});
        });
        log_.push_back("auto-resolve from tactical: winner " + std::to_string(result.winner));
    }
    last_end_.valid = true;  // the battle-end screen's figures (presentation)
    last_end_.winner = result.winner;
    last_end_.attacker = battle_->request().info.attacker;
    last_end_.defender = battle_->request().info.defender;
    last_end_.frames = battle_->frame();
    last_end_.space = battle_->request().info.kind == galactic::ConflictKind::Space;
    last_end_.planet = battle_->request().info.planet;
    last_end_.bounty = battle_->stats().bounty_by_player;  // #1150
    // --- end P4 sim ---
#ifdef ALAMO_SIM_HAVE_STORY
    if (StorySession* s = host.story()) s->end_battle(result.winner, host.frame());  // L1/S4 wave 2a: VICTORY
#endif
    const bool corruption_battle = corruption_active_.player >= 0;  // battle host: TACTICAL_GAPS 4.8 (read before corruption_end)
    corruption_end(result.winner);  // S4: corruption mission result (the story session applied it when attached)
    if (opt_.object_removed)  // battle host: every battle object leaves the mode (galactic AI survival learning)
        for (const TacticalBattle::RemovalRecord& r : battle_->removals()) opt_.object_removed(r.owner, r.object_type, r.original_type, r.survived);
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    ai_end();  // A1 stage 2: plans released before the mode pops
#endif
    if (const tactical::fog::FogOfWar* f = battle_->fog()) {  // fog: carry FOW-active / render option forward
        fog_active_ = f->fow_active();
        fog_render_ = f->render_option();
    }
    if (opt_.battle_dropping) opt_.battle_dropping(*battle_);  // #50 t09: the last tick's presentation events
    remove_battle_chunks();  // N1 stage 2
    host.end_game_mode();
    battle_.reset();
#ifdef ALAMO_SIM_HAVE_STORY
    story_bridge_.reset();
#ifdef ALAMO_LUA_HAVE_FOG
    story_fog_.fog = nullptr;  // fog follow-up: the battle's fog is gone; old LuaFOWCells handles become no-ops
    story_fog_.cells.clear();
#endif
#endif
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    if (GalacticMode* g = host.galactic_mode())
        for (CreditTransfer& ct : credits_)
            if (galactic::econ::CreditAccount* acct = g->sim()->credit_account(ct.player))
                // 0x614a70 returns the leftover through Add_Credits with notify on (A2K_T10_CREDIT_NOTIFY_RE Q3) [H].
                g->sim()->notify_ai_credits(ct.player, ai::tactical::end_land_battle_credits(*acct, ct.state, g->sim()->ai_credit_multiplier(ct.player)));
    credits_.clear();
#endif
    // P4 sim: an auto-resolved battle was written back above. battle host: a corruption mission skips the normal write-back
    // and BattleWon / Lost (ConflictManager::finish_corruption_mission, TACTICAL_GAPS 4.8).
    const galactic::LinkedResolution resolution = lk_.resolution;  // GOM+0x61c, cleared by every battle end
    lk_.resolution = galactic::LinkedResolution::None;
    if (direct_) {
        direct_ = false;  // start_map_battle: nothing to write back
    } else {
        linked_end_battle();
        if (!auto_resolved) {
            if (corruption_battle) cm_->finish_corruption_mission(result);
            else cm_->finish_battle(result, resolution);
        }
    }
}

bool CampaignBattles::start_map_battle(galactic::BattleRequest r) {
    if (!opt_.tactical || battle_ || pending_ || !loader_) return false;
    terrain::MapData map;
    if (!loader_(r.map, map) || map.is_space() != (r.info.kind == galactic::ConflictKind::Space)) {
        log_.push_back("map " + r.map + " not loaded as a " + std::string(r.info.kind == galactic::ConflictKind::Space ? "space" : "land") +
                       " map: no map battle");
        return false;
    }
    // the battle's model files load now (session load), not in its first tick's setup.
    if (GalacticMode* g = host_->galactic_mode(); g && g->sim() && catalog_)
        TacticalBattle::prepare_models(*catalog_, *g->sim(), *rules_, r, map, host_->parallel_for());
    pending_req_ = std::move(r);
    pending_map_ = std::move(map);
    pending_ = true;
    direct_ = true;
    host_->scoring_map_battle();  // mcx6 t07 (legacy docs/re/GAME_SCORING.md §9.1): the scoring script sees no galactic mode
    return true;
}

// --- P4 sim (owner: galactic agent): campaign_battles.hpp auto_resolve_battle ---
bool CampaignBattles::auto_resolve_battle(int32_t player) {
    if (!battle_ || !cm_ || !cm_->battle_active() || ar_requested_) return false;
    if (!battle_->stop_for_auto_resolve(player)) return false;
    ar_requested_ = true;
    return true;
}
// --- end P4 sim ---

void CampaignBattles::apply_ai_difficulty(int32_t player, int32_t difficulty) {
    if (!battle_) return;
    battle_->refresh_ai_difficulty(player);
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (ai_) ai_->set_difficulty(player, difficulty);
#else
    (void)difficulty;
#endif
}

bool CampaignBattles::change_owner(objects::ObjectHandle h, int32_t owner) {
    // S10-int: Lua Change_Owner on a tactical host (ObjectBridge::change_owner, L1/S4 ask).
    TacticalMode* tm = host_->tactical();
    if (!battle_ || !tm) return false;
    return battle_->script_change_owner(*tm, h, owner);  // OI host: non-battle objects too (store + trees)
}

// --- S4 (owner: S4 agent): corruption missions (campaign_battles.hpp start_corruption, galactic special_data.hpp
// CorruptionChoiceDef) ---
CampaignBattles::CorruptionStart CampaignBattles::start_corruption(PlanetIndex planet, int32_t player, int8_t type,
                                                                   std::vector<objects::ObjectHandle> units) {
    GalacticMode* g = host_->galactic_mode();
    if (!g || !g->sim() || !cm_) return CorruptionStart::Refused;
    galactic::GalacticSim& gs = *g->sim();
    if (planet >= gs.planets().size() || player < 0 || static_cast<size_t>(player) >= gs.players().size()) return CorruptionStart::Refused;
    const galactic::PlanetState& ps = gs.planets()[planet];
    // §4.5 steps: a planet without corruption in progress (+0x2f4 == -1) [the destroyed / blocked bytes: not modelled];
    // the planet type's first choice of that type; credits >= cost (the int-rounded Credit_Cost); the charge and the
    // unit requirement are GalacticSim::corruption_charge's (below).
    if (!ps.is_planet || ps.owner == player || ps.corruption != galactic::kCorruptionNone) return CorruptionStart::Refused;
    const galactic::CorruptionChoiceDef* o = gs.corruption_choice(planet, type);
    if (!o) return CorruptionStart::Refused;
    const float cost = static_cast<float>(o->credit_cost_rounded);
    if (gs.credits(player) < cost) return CorruptionStart::Refused;
    // Mission only with a tactical slot, a non-AI corrupting player, single player [§4.5; AI corrupters apply directly].
    const bool mission = o->tactical && gs.players()[static_cast<size_t>(player)].human;
    // the mission's record names the planet owner's faction (0x28bd70 refuses an empty defender name).
    std::string defender_faction;
    if (ps.owner >= 0 && static_cast<size_t>(ps.owner) < gs.players().size()) {
        const uint32_t f = gs.players()[static_cast<size_t>(ps.owner)].faction;
        if (f < gs.rules().factions.size()) defender_faction = gs.rules().factions[f].name;
    }
    if (mission && (lk_.present || defender_faction.empty() || o->tactical_map.empty())) return CorruptionStart::Refused;
    // --- P4 sim (owner: galactic agent): the executor's order (P4_SIM_SYSTEMS §5.2): credits, the charge, then the
    // planet type's Required_Unit check (no refund when it fails) and the consumed prerequisites.
    if (gs.corruption_charge(player, planet, type, cost) != galactic::CorruptionCharge::Charged) return CorruptionStart::Refused;
    // --- end P4 sim ---
    if (!mission) {
        // GRC 4.3: the direct path starts the timed gain (wrapper 0x3f6810, 5.0 s); completion runs in the planet service.
        gs.begin_corruption_gain(planet, type, player, 5.0f);
        gs.count_corruption(player, type);  // P4 sim: completed-corruption counter (0x2820a0)
        log_.push_back("corruption: type " + std::to_string(type) + " started (5 s)");
        corruption_speech_.push_back({CorruptionSpeechNote::Kind::Success, planet, player, type});  // #62 t05: 0x52bf50
        return CorruptionStart::Applied;
    }
    // story t08 (L1_S4_REMAINING §4.5 mission path): 0x28bd70 writes the record, 0x28f590 starts it at once (no normal
    // conflict, so no ground unit has to be in orbit). The other record fields keep the reset values of 0x28c640 [port: the
    // executor's arguments for them are not traced]: not sandbox, P9 1, P10 / P11 off, no resolution, banner on, flagship on.
    LinkedRecord rec;
    rec.kind = o->tactical_space ? galactic::ConflictKind::Space : galactic::ConflictKind::Land;
    rec.planet = planet;
    rec.attacker = player;
    rec.map = o->tactical_map;
    rec.defender = defender_faction;
    rec.plots = o->tactical_plots;
    rec.resolution = galactic::LinkedResolution::None;
    rec.corruption_type = type;
    if (!units.empty()) lk_.last_invade = std::move(units);  // [port] the caller's units stand in for the last-invade vector
    bool ok = queue_linked(std::move(rec));
    if (ok) {
        lk_.source = "corruption: mission";
        ok = start_linked_record() != LinkedStart::Refused;  // waiting (banner, another conflict) still counts as queued
    }
    log_.push_back("corruption: type " + std::to_string(type) + " mission on " + o->tactical_map + (ok ? " queued" : " refused"));
    if (!ok) {
        if (cost > 0.0f) gs.add_credits(player, cost, false);  // [port] refunded when the battle cannot be queued (the charge is notify off)
        return CorruptionStart::Refused;
    }
    return CorruptionStart::MissionQueued;
}

// --- story t07 / t08 (owner: link-tactical): the linked-battle record (campaign_battles.hpp, BT §2.7 / §2.9) ---
bool CampaignBattles::queue_linked(LinkedRecord r) {
    GalacticMode* g = host_->galactic_mode();
    if (lk_.present || !g || !g->sim() || !cm_) return false;
    const bool kind_ok = r.kind == galactic::ConflictKind::Land || r.kind == galactic::ConflictKind::Space;
    if (!kind_ok || r.planet >= g->sim()->planets().size() || r.attacker < 0 || r.map.empty() || r.defender.empty()) return false;
    r.banner_shown = false;
    lk_.record = std::move(r);
    lk_.present = true;
    lk_.source.clear();
    g->sim()->queue_linked_battle();            // 0x140b30545 (REMAINING_GAPS 6.4)
    lk_.presentation.skip_battle_dialog = true;  // 0x140b305ed
    return true;
}

bool CampaignBattles::linked_waits_banner(const LinkedRecord& r) const {
    // The one-button pending banner waits for the player's Begin only where a battle dialog answers (a decide callback that
    // returns Pending: the game host's ask_battle_choice); headless runs answer it at once [port].
    if (!cm_ || !cm_->decide) return false;
    galactic::ConflictInfo c;
    c.kind = r.kind;
    c.planet = r.planet;
    c.attacker = r.attacker;
    c.map = r.map;
    if (GalacticMode* g = host_->galactic_mode(); g && g->sim()) c.defender = g->sim()->player_of_faction(r.defender);
    return cm_->decide(c) == galactic::BattleChoice::Pending;
}

CampaignBattles::LinkedStart CampaignBattles::start_linked_record() {
    if (!lk_.present) return LinkedStart::NoRecord;
    if (lk_.banner_up) return LinkedStart::Banner;
    GalacticMode* g = host_->galactic_mode();
    if (!g || !g->sim() || !cm_ || battle_ || pending_) return LinkedStart::Waiting;
    galactic::GalacticSim& gs = *g->sim();
    // Step 1: a normal conflict's pending vote is up (Strategic_Queue_Tactical_Battles, pause raised, state 0): wait.
    if (rules_->queue_tactical_battles && cm_->vote_open()) return LinkedStart::Waiting;
    // [port] another conflict is active: the record waits, except that under the story block that conflict gives way (a1j t05,
    // A1_READINGS §31.7: the 0x2be640 state-3 path, state -1 then 0x28f590). The original takes over in every case.
    if (cm_->state() != galactic::ConflictState::Idle && (!gs.story_block() || cm_->vote_open() || !cm_->yield_to_linked()))
        return LinkedStart::Waiting;
    LinkedRecord& rec0 = lk_.record;
    const bool space = rec0.kind == galactic::ConflictKind::Space;
    const std::string what = (lk_.source.empty() ? std::string("linked battle") : lk_.source) + (space ? " space" : " land") +
                             (rec0.sandbox ? " sandbox" : "");
    // Step 2: the pending banner (P13), once per record.
    if (rec0.banner && !rec0.banner_shown) {
        rec0.banner_shown = true;
        if (linked_waits_banner(rec0)) {
            lk_.banner_up = true;
            g->push_pause();  // 0x28bb80 inline: one galactic pause level while the banner is up
            log_.push_back(what + " banner");
            return LinkedStart::Banner;
        }
    }
    // Step 3: the record is copied and cleared (0x28c640), then checked.
    const LinkedRecord rec = std::move(lk_.record);
    lk_.record = LinkedRecord{};
    lk_.present = false;
    const bool valid = (rec.kind == galactic::ConflictKind::Land || space) && rec.attacker >= 0 && rec.planet < gs.planets().size() &&
                       gs.planets()[rec.planet].is_planet && !rec.map.empty();
    if (!valid) {
        gs.clear_linked_battle();
        log_.push_back(what + " refused");
        return LinkedStart::Refused;
    }
    // Step 4: the defender (-1 when the faction is unknown: the queueing derives one), GOM+0x61c, P9-P11.
    lk_.resolution = rec.resolution;
    LinkedPresentation& pr = lk_.presentation;
    pr.arrival = rec.arrival;
    pr.arrival_cinematic = rec.arrival != 0;  // 0x2cbb50: 0 -> both off, 2 -> both on, anything else -> +0x34e only
    pr.hyperspace_hold = rec.arrival == 2;
    pr.presentation_a = rec.presentation_a;
    pr.letterbox = rec.presentation_a && rec.arrival != 1;
    pr.presentation_b = rec.presentation_b;
    // Steps 5-7: queued at the front and started at once (ConflictManager::start_linked); land takes the last-invade vector.
    galactic::ConflictManager::LinkedBattle b;
    b.kind = rec.kind;
    b.planet = rec.planet;
    b.attacker = rec.attacker;
    b.defender = gs.player_of_faction(rec.defender);
    b.map = rec.map;
    b.sandbox = rec.sandbox;
    b.forced_type = rec.forced_type;
    b.flagship_split = rec.flagship_split;
    if (!space) {
        b.units = std::move(lk_.last_invade);
        lk_.last_invade.clear();
    }
    const bool ok = cm_->start_linked(std::move(b));
    log_.push_back(what + (ok ? " started" : " refused"));
    if (!ok) {  // §2.9.7 [port]: refused and logged (the original starts the battle anyway)
        lk_.resolution = galactic::LinkedResolution::None;
        gs.clear_linked_battle();
        return LinkedStart::Refused;
    }
    if (rec.corruption_type >= 0)  // §4.5: the pending corruption mission (0x28bbf0) of this battle
        corruption_queued_.push_back({rec.planet, rec.attacker, rec.corruption_type, rec.kind, rec.plots});
    // #999: 0x28f590 starts a land record through Land_Invade 0x2b0520, which announces the invasion; for the pending
    // corruption mission's attacker it plays the mission speech instead (the Commencing note at the push).
    else if (!space)
        gs.land_invade_presented(rec.attacker, rec.planet);
    return LinkedStart::Started;
}

bool CampaignBattles::linked_begin() {
    if (!lk_.banner_up) return false;
    lk_.banner_up = false;
    if (GalacticMode* g = host_->galactic_mode()) g->pop_pause();
    return true;  // the record starts at the next hook (start_linked_record: the banner was shown)
}

void CampaignBattles::linked_end_battle() {
    lk_.presentation.last_battle_skipped_dialog = lk_.presentation.skip_battle_dialog;
    lk_.presentation.skip_battle_dialog = false;
}

namespace {
template <class Ar, class Rec>
void linked_record_io(Ar& a, Rec& r) {
    a(r.kind, r.planet, r.attacker, r.map, r.defender, save_io::type(r.forced_type), r.plots, r.sandbox, r.arrival, r.presentation_a, r.presentation_b);
    a(r.resolution, r.banner, r.flagship_split, r.banner_shown, r.corruption_type);
}
template <class Ar, class Pr>
void linked_presentation_io(Ar& a, Pr& p) {
    a(p.arrival, p.arrival_cinematic, p.hyperspace_hold, p.presentation_a, p.letterbox, p.presentation_b, p.skip_battle_dialog,
      p.last_battle_skipped_dialog);
}
}  // namespace

void CampaignBattles::write_linked(ByteWriter& w) const {
    save_io::Out o(w);
    o(lk_.present, lk_.banner_up, lk_.source, lk_.resolution, lk_.last_invade, lk_.triggers_seen);
    LinkedRecord rec = lk_.record;
    linked_record_io(o, rec);
    LinkedPresentation pr = lk_.presentation;
    linked_presentation_io(o, pr);
}

void CampaignBattles::read_linked(ByteReader& r, LinkedState& out) {
    save_io::In in(r);
    in(out.present, out.banner_up, out.source, out.resolution, out.last_invade, out.triggers_seen);
    linked_record_io(in, out.record);
    linked_presentation_io(in, out.presentation);
    if (static_cast<uint8_t>(out.resolution) > static_cast<uint8_t>(galactic::LinkedResolution::DestroyAi) ||
        static_cast<uint8_t>(out.record.resolution) > static_cast<uint8_t>(galactic::LinkedResolution::DestroyAi))
        r.fail();
}

// ---- CRC chunks (registered by attach) ----------------------------------------------------------------------------

void CampaignBattles::register_crcs(CrcRegistry& reg) const {
    cm_->register_crc(reg, "galactic.conflicts");
    reg.add("battle.state", [this](StateHasher& h) { hash_state(h); });  // the bodies are named members
    reg.add("battle.movement", [this](StateHasher& h) { hash_movement(h); });
    reg.add("battle.combat", [this](StateHasher& h) { hash_combat(h); });
    // S10-int: S9 state (abilities.objects + combat.ext), speed factors, particles / containers / dummies.
    reg.add("battle.abilities", [this](StateHasher& h) { hash_abilities(h); });
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (opt_.tactical_ai)  // A1 stage 2 (opt-in: existing goldens keep their system list)
        reg.add("battle.ai", [this](StateHasher& h) { hash_ai(h); });
#endif
}

void CampaignBattles::register_session_chunks() {
    // N1 (owner: n1-host): the conflict manager and the between-battle state save with the session.
    SaveParticipant conflicts;
    conflicts.name = "galactic.conflicts";
    conflicts.write = [this](ByteWriter& w) { write_system(*cm_, w); };
    conflicts.read = [this](ByteReader& r) { return read_system(*cm_, r); };
    host_->add_save_participant(std::move(conflicts));
    SaveParticipant state;
    state.name = "battles";
    state.write = [this](ByteWriter& w) { write_state(w); };
    state.read = [this](ByteReader& r) { return read_state(r); };
    state.blocker = [this] { return save_blocker(); };
    state.rebuild = [this] { return rebuild(); };  // N1 stage 2: a save taken during a battle
    host_->add_save_participant(std::move(state));
}

void CampaignBattles::hash_state(StateHasher& h) const {
    h.boolean(battle_ != nullptr);
    if (battle_) battle_->hash(h);
    // AI_GALACTIC_TOKENS §9.4: the planets' persisted tactical built objects, planet order, only planets with
    // records (none: no bytes).
    if (const GalacticMode* gm = host_->galactic_mode(); gm && gm->sim()) {
        const std::span<const galactic::PlanetState> planets = gm->sim()->planets();
        for (size_t pl = 0; pl < planets.size(); ++pl) {
            const std::vector<galactic::PersistedBuiltObject>& v = planets[pl].built_objects;
            if (v.empty()) continue;
            h.u32(static_cast<uint32_t>(pl));
            h.u32(static_cast<uint32_t>(v.size()));
            for (const galactic::PersistedBuiltObject& r : v) {
                h.u32(r.type);
                h.f32(r.x);
                h.f32(r.y);
                h.f32(r.z);
                h.i32(r.base_level);
                h.i32(r.owner);
            }
        }
    }
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    h.u32(static_cast<uint32_t>(credits_.size()));
    for (const CreditTransfer& ct : credits_) {
        h.i32(ct.player);
        ct.state.hash(h);
    }
#else
    h.u32(0);  // no credit transfers (same layout without engine/ai)
#endif
    hash_linked(h);  // story t07 / t08 (no bytes while the linked state is at its defaults)
}

void CampaignBattles::hash_movement(StateHasher& h) const {
    h.boolean(battle_ != nullptr);
    if (battle_) battle_->movement().hash_units(h);
}

void CampaignBattles::hash_combat(StateHasher& h) const {
    h.boolean(battle_ != nullptr);
    if (!battle_) return;
    const tactical::combat::CombatSystem& c = battle_->combat();
    c.hash_units(h);
    c.hash_projectiles(h);
    c.hash_modifiers(h);
    c.hash_delayed(h);
}

void CampaignBattles::hash_abilities(StateHasher& h) const {
    h.boolean(battle_ != nullptr);
    if (battle_) battle_->hash_abilities(h);
}

#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
void CampaignBattles::hash_ai(StateHasher& h) const {
    h.boolean(ai_ != nullptr);
    if (ai_) ai_->hash(h);
}
#endif

void CampaignBattles::hash_linked(StateHasher& h) const {
    const LinkedPresentation& p = lk_.presentation;
    const bool presentation_default = p.arrival == 0 && !p.arrival_cinematic && !p.hyperspace_hold && !p.presentation_a && !p.letterbox &&
                                      !p.presentation_b;
    if (!lk_.present && !lk_.banner_up && lk_.resolution == galactic::LinkedResolution::None && presentation_default) return;
    h.u32(0x4C4B5444u);  // "LKTD"
    h.boolean(lk_.present);
    h.boolean(lk_.banner_up);
    h.u8(static_cast<uint8_t>(lk_.resolution));
    h.i32(p.arrival);
    for (const bool f : {p.arrival_cinematic, p.hyperspace_hold, p.presentation_a, p.letterbox, p.presentation_b}) h.boolean(f);
    if (!lk_.present) return;
    const LinkedRecord& r = lk_.record;
    h.u8(static_cast<uint8_t>(r.kind));
    h.u32(static_cast<uint32_t>(r.planet));
    h.i32(r.attacker);
    h.str(r.map);
    h.str(r.defender);
    h.u32(r.forced_type);
    h.str(r.plots);
    h.i32(r.arrival);
    h.u8(static_cast<uint8_t>(r.resolution));
    for (const bool f : {r.sandbox, r.presentation_a, r.presentation_b, r.banner, r.flagship_split, r.banner_shown}) h.boolean(f);
    h.i32(r.corruption_type);
}
// --- end story t07 / t08 ---

// Missions whose conflict left the queues without a battle (dropped by the validation, auto-resolved) are forgotten.
void CampaignBattles::corruption_prune() {
    if (corruption_queued_.empty() || !cm_) return;
    auto queued = [this](const CorruptionMission& c) {
        for (const auto* q : {&cm_->land_queue(), &cm_->space_queue()})
            for (const galactic::ConflictInfo& i : *q)
                if (i.planet == c.planet && i.attacker == c.player && i.kind == c.kind) return true;
        return false;
    };
    std::erase_if(corruption_queued_, [&](const CorruptionMission& c) {
        if (queued(c)) return false;
        log_.push_back("corruption: mission for type " + std::to_string(c.type) + " dropped (no battle)");
        return true;
    });
}

void CampaignBattles::corruption_push() {
    corruption_active_ = CorruptionMission{};
    for (size_t i = 0; i < corruption_queued_.size(); ++i) {
        const CorruptionMission c = corruption_queued_[i];  // battle host: a copy (the element is erased below; ASan container-overflow)
        if (c.planet != pending_req_.info.planet || c.player != pending_req_.info.attacker || c.kind != pending_req_.info.kind) continue;
        corruption_active_ = c;
        corruption_speech_.push_back({CorruptionSpeechNote::Kind::Commencing, c.planet, c.player, c.type});  // #62 t05
        corruption_queued_.erase(corruption_queued_.begin() + static_cast<std::ptrdiff_t>(i));
        log_.push_back("corruption: mission battle for type " + std::to_string(c.type));
        return;
    }
}

void CampaignBattles::corruption_end(int32_t winner) {
    if (corruption_active_.player < 0) return;
    const CorruptionMission c = corruption_active_;
    corruption_active_ = CorruptionMission{};
    const bool won = winner == c.player;
    log_.push_back(std::string("corruption: mission ") + (won ? "won" : "lost"));
    corruption_speech_.push_back({won ? CorruptionSpeechNote::Kind::Success : CorruptionSpeechNote::Kind::Failure, c.planet, c.player, c.type});
    if (won)  // P4 sim: a won mission counts as a completed corruption [M] (P4_SIM_SYSTEMS §5.2 / §8 item 8)
        if (GalacticMode* gm = host_->galactic_mode(); gm && gm->sim()) gm->sim()->count_corruption(c.player, c.type);
#ifdef ALAMO_SIM_HAVE_STORY
    if (host_->story()) return;  // StorySession::end_battle applied it (route_corruption_mission)
#endif
    GalacticMode* g = host_->galactic_mode();
    if (won && g && g->sim() && c.planet < g->sim()->planets().size())  // GRC 4.3: timed gain over GMM +0x1FC (5 s)
        g->sim()->begin_corruption_gain(c.planet, c.type, c.player, 5.0f);
}

void CampaignBattles::story_load_map(galactic::BattleRequest& r) {
#ifdef ALAMO_SIM_HAVE_STORY
    StorySession* s = host_->story();
    if (!s) return;
    const bool space = r.info.kind == galactic::ConflictKind::Space;
    s->load_tactical_map(r.info.planet, space, host_->frame());
    const std::string map = s->take_tactical_map(space);
    if (map.empty()) return;
    log_.push_back("story: SET_TACTICAL_MAP " + map + " replaces " + r.map);
    r.map = map;
    r.story_map = true;  // the Mission load dialogs
#else
    (void)r;
#endif
}
// --- end S4 ---

#ifdef ALAMO_SIM_HAVE_STORY
// --- L1/S4 wave 2a story hookup (story_session.hpp "battle-host calls") ---
void CampaignBattles::story_begin(SimHost& host, GameMode& mode) {
    if (!bridge_before_spawn_) story_bridge_begin(host, mode);
    bridge_before_spawn_ = false;
#ifdef ALAMO_LUA_HAVE_FOG
    story_fog_.epoch = fought_;  // modc t32 review: the early bridge ran before ++fought_; the epoch is this battle's number
#endif
    StorySession* s = host.story();
    if (!s || !battle_ || !story_bridge_) return;
    StoryBattleStart st;
    st.request = &pending_req_;
    st.store = &mode.primary();
    st.bridge = story_bridge_.get();
    st.map_secondary_type = battle_->map_secondary_type();  // #1239
    story_fog_start(st);
    if (corruption_active_.player >= 0 && !corruption_active_.plots.empty()) st.plots_file = corruption_active_.plots;  // S4 mission plots
    std::vector<std::string> diag;
    s->begin_battle(st, host.frame(), &diag);
    for (std::string& d : diag) log_.push_back(std::move(d));
    if (corruption_active_.player >= 0) s->set_corruption_mission(corruption_active_.player, corruption_active_.type);  // S4
}

void CampaignBattles::story_bridge_begin(SimHost& host, GameMode& mode) {
    StorySession* s = host.story();
    // q6: the battle's game-object scripts use this bridge too, so it is built without a story session as well when the
    // host runs object scripts (SimConfig::object_scripts; off by default, so the sessions before q6 are unchanged).
    ObjectScriptHost* scripts = host.object_scripts();
    if ((!s && !scripts) || !battle_) return;
    story_bridge_ = std::make_unique<lua::ObjectBridge>();
    lua::ObjectBridge& b = *story_bridge_;
    // abilities / ability_frame come from make_object_bridge below (TacticalBattle::bind_script_abilities).
#ifdef ALAMO_SIM_HAVE_ANIM
    if (opt_.animation) b.anim = &opt_.animation->world(mode);
#endif
    SimHost* h = &host;
    // the battle lifecycle (Spawn_Unit, companies, Take_Damage, Change_Owner, Despawn) through the battle, for
    // every session with this bridge (before, the spawn / damage hooks were set with object scripts only, and the story
    // VMs' Spawn_Unit / Take_Damage / Despawn wrote the bare store).
    make_object_bridge(*battle_, [h] { return h->tactical(); }, b);
    // #815: the battle hooks of the story VMs (and, with object scripts, of the game-object VMs) from the one wiring
    // (battle_script_hooks.hpp); the battle and its mode are looked up when a script calls (the bridge is built before the
    // mode is the host's current one, and outlives the battle).
    story_hooks_ = lua::ScriptHooks{};
    story_transports_ = lua::CinematicTransports{};
    {
        BattleScriptHookSource src;
        src.battle = [this] { return battle_.get(); };
        src.mode = [h] { return h->tactical(); };
        src.id_of = [h](objects::ObjectHandle o) {
            TacticalMode* tm = h->tactical();
            return tm ? tm->primary().id(o) : objects::kNoObjectId;
        };
        src.host = h;
        src.resume_hyperspace_in = [this] { resume_hyperspace_in(); };  // story t12
        // ref5 t04 (Get_Bribe_Cost, §2.8): -1 without a parent galactic mode (a skirmish).
        src.battle_planet_corruption = [this, h]() {
            auto* gm = h->galactic_mode();
            const PlanetIndex p = pending_req_.info.planet;
            if (!gm || !gm->sim() || p == kInvalidPlanet || p >= gm->sim()->planets().size()) return -1;
            return gm->sim()->corrupted(p) ? 1 : 0;
        };
        // Prevent_AI_Usage -> the owner's AI free store. [port] Object-script sessions only.
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
        src.prevent_ai_usage = [this, h](objects::ObjectHandle u, bool on) {
            TacticalMode* tm = h->tactical();
            if (!ai_ || !tm || !tm->primary().alive(u)) return lua::PreventAiResult::NoAiPlayer;
            const objects::ObjectStore& s2 = tm->primary();
            return ai_->prevent_ai_usage(s2.id(u), s2.owner(u), on);  // #633: queued with the AI lane on
        };
#else
        src.prevent_ai_usage = [](objects::ObjectHandle, bool) { return lua::PreventAiResult::NoAiPlayer; };
#endif
#ifdef ALAMO_LUA_HAVE_FOG
        src.fog_set_globals = [this](bool fow_active, bool render_option) {
            fog_active_ = fow_active;
            fog_render_ = render_option;
            if (battle_) battle_->set_fog_active(fow_active, render_option);  // battle host (fog agent ask): the battle's carried flags
        };
#endif
        BattleScriptHookSlots slots{b, story_hooks_};
#ifdef ALAMO_LUA_HAVE_FOG
        slots.fog = &story_fog_;
#endif
        wire_battle_script_hooks(scripts ? BattleVm::ObjectScripts : BattleVm::Story, std::move(src), slots);
    }
    b.pipeline = &host.pipeline();
    // S7 t31 (AI_TACTICAL §7.3.3): signal 0xb of every host reaches the story VMs' Activate_Ability blocks (the unit, and its
    // team container); their own Activate_Ability raises it through the battle. The listener dies with the battle.
    battle_->add_order_replaced_listener([this](objects::ObjectId id) {
        TacticalMode* tm = host_->tactical();
        if (!story_bridge_ || !tm) return;
        story_bridge_->order_replaced(id);
        const objects::ObjectStore& st = tm->primary();
        const objects::ObjectHandle oh = st.find(id);
        const objects::ObjectHandle team = st.exists(oh) ? st.container(oh) : objects::ObjectHandle{};
        if (team && st.id(team) != id) story_bridge_->order_replaced(st.id(team));
    });
    story_hooks_.transports = &story_transports_;
    b.script_hooks = &story_hooks_;
    // The bridge's per-tick unit control: mcx6 (MCX6_T05_CINEMATIC_BINDINGS §2) Do_End_Cinematic_Cleanup's suspension in every
    // session with this bridge (no locomotor run, no weapon fire); STY1 t01's Prevent_All_Fire / Suspend_Locomotor /
    // Set_Cannot_Be_Killed / Override_Max_Speed / Set_In_Limbo / capture switch only with object scripts.
    {
        const lua::ObjectBridge* sb = &b;
        const bool sty1 = scripts != nullptr;
        battle_->set_script_unit_control(sb, [sb, sty1](objects::ObjectId id) {
            TacticalBattle::ScriptUnitControl c;
            if (const lua::ScriptObjectState* s = sb->find_state(id)) {
                if (sty1) {
                    c.no_fire = s->prevent_all_fire;
                    c.loco_suspended = s->locomotor_suspended;
                    c.cannot_die = s->cannot_be_killed;
                    c.max_speed = s->max_speed_override;
                    c.limbo = s->in_limbo;
                    c.capture_disabled = s->capture_disabled;
                }
                if (s->end_cinematic_suspended) c.loco_suspended = c.no_fire = true;
            }
            return c;
        });
    }
    story_motion_.clear();
    story_base_ids_.clear();
    if (GalacticMode* g = host.galactic_mode(); g && g->sim()) {
        const objects::ObjectStore& gst = g->sim()->store();
        if (gst.exists(pending_req_.starbase)) story_base_ids_.push_back(gst.id(pending_req_.starbase));
        for (const objects::ObjectHandle sh : pending_req_.structures)
            if (gst.exists(sh)) story_base_ids_.push_back(gst.id(sh));
    }
    story_fog_begin();  // fog follow-up
    if (scripts) {  // q6: the object-script VMs share this bridge
        scripts->set_bridge(mode.primary(), &b);
#if defined(ALAMO_LUA_PLAYERS)
        scripts->set_player_world(mode.primary(), s ? s->player_world() : host.object_script_players());
#endif
    }
}

// This tick's combat deaths and hardpoint destructions -> StorySession::notify_tactical (names resolved now).
void CampaignBattles::story_feed(SimHost& host) {
    StorySession* s = host.story();
    if (!s || !battle_ || !s->battle_attached()) return;
    const tactical::combat::CombatSystem& cs = battle_->combat();
    for (const tactical::combat::HardpointEvent& e : cs.hardpoint_events()) {
        TacticalStoryNotification n;
        n.kind = TacticalStoryEvent::HardpointDestroyed;
        n.object = e.owner;
        if (cs.has_unit(e.owner)) {  // HardPoints list entry -> HardpointDesc name
            const auto& unit = cs.data().units[cs.desc_index(e.owner)];
            if (e.index < unit.hardpoints.size() && unit.hardpoints[e.index] < cs.data().hardpoints.size())
                n.name = cs.data().hardpoints[unit.hardpoints[e.index]].name;
        }
        if (!n.name.empty()) s->notify_tactical(n);  // the attacker is not in the event: no filter owner
    }
    for (const tactical::combat::DeathEvent& d : cs.deaths()) {
        TacticalStoryNotification n;
        n.kind = TacticalStoryEvent::Destroyed;
        n.object = d.id;
        n.other = d.killer == tactical::combat::kNoObject ? 0 : d.killer;
        s->notify_tactical(n);
    }
    // STORY_GENERIC names raised by the battle (hyperspace / bombard / ability) and the super laser's shot.
    for (const TacticalBattle::StoryGeneric& g : battle_->records().story_generics()) s->notify_ui({StoryUiEvent::Generic, g.player, 0, g.name, true});
    for (const tactical::abilities::SpecialWeaponEvent& e : battle_->records().special_weapon_events())
        if (e.kind == tactical::abilities::SwEventKind::Fired && battle_->is_space_battle())
            s->notify_ui({StoryUiEvent::Generic, -1, 0, "super_laser_fired", true});  // [port] any space special weapon fire
    // --- L1/S4 wave 2b feeds ---
    TacticalMode* tm = host.tactical();
    if (!tm) return;
    objects::ObjectStore& store = tm->primary();
    // STORY_DESTROY_BASE: the dead object stands for the request's starbase / a ground structure [inferred].
    for (const tactical::combat::DeathEvent& d : cs.deaths()) {
        const objects::ObjectHandle dh = store.find(d.id);
        if (!dh || std::find(story_base_ids_.begin(), story_base_ids_.end(), store.parent_mode_id(dh)) == story_base_ids_.end()) continue;
        TacticalStoryNotification n;
        n.kind = TacticalStoryEvent::BaseDestroyed;
        n.object = d.id;
        s->notify_tactical(n);
    }
    // STORY_REINFORCE: reserve units deployed this tick.
    for (const objects::ObjectId id : battle_->records().story_reinforced()) {
        TacticalStoryNotification n;
        n.kind = TacticalStoryEvent::Reinforced;
        n.object = id;
        s->notify_tactical(n);
    }
    // STORY_UNIT_ARRIVED (reached its ordered destination) / STORY_FULL_STOP (speed fell to 0) [inferred: the
    // original's dispatch sites are not traced], from the movement state transitions, ascending id.
    const tactical::movement::MovementSystem& mv = battle_->movement();
    for (const objects::ObjectId id : mv.unit_ids()) {
        const tactical::movement::UnitView v = mv.view(id);
        const uint8_t now = static_cast<uint8_t>((v.arrived ? 1u : 0u) | (v.speed > 0.0f ? 2u : 0u));
        const auto it = story_motion_.find(id);
        const uint8_t before = it == story_motion_.end() ? uint8_t{0} : it->second;
        story_motion_[id] = now;
        TacticalStoryNotification n;
        n.object = id;
        if ((now & 1u) && !(before & 1u)) {
            n.kind = TacticalStoryEvent::UnitArrived;
            s->notify_tactical(n);
        }
        if (!(now & 2u) && (before & 2u)) {
            n.kind = TacticalStoryEvent::FullStop;
            s->notify_tactical(n);
        }
    }
    // --- S4 (owner: S4 agent): STORY_GARRISON_UNIT (name = the entering unit's type, filter owner = its owner, other =
    // the holder [inferred: SingleObjectName on the unit]) and STORY_CAPTURE_STRUCTURE (the captured structure, filter
    // owner = its new owner) from this tick's battle garrison / capture events. ---
    for (const TacticalBattle::StoryGarrisonEvent& e : battle_->records().story_garrisoned()) {
        TacticalStoryNotification n;
        n.kind = TacticalStoryEvent::Garrisoned;
        n.object = e.unit;
        n.other = e.holder;
        s->notify_tactical(n);
    }
    for (const TacticalBattle::StoryCaptureEvent& e : battle_->records().story_captured()) {
        TacticalStoryNotification n;
        n.kind = TacticalStoryEvent::StructureCaptured;
        n.object = e.object;
        n.player = e.new_owner;
        s->notify_tactical(n);
    }
    // STORY_CAPTURE_HERO has no dispatcher in 1.121 (legacy docs/re/L1_S4_REMAINING.md §4.3): never fed.
    // --- end S4 ---
    // Create_Cinematic_Transport landing machines (script_gaps.hpp): clip lengths unknown here (the default), the
    // take-off end destroys the transport.
    if (!story_transports_.entries().empty()) {
        std::vector<objects::ObjectId> gone;
        for (const lua::CinematicLanding& l : story_transports_.entries())
            if (!store.alive(store.find(l.id))) gone.push_back(l.id);
        for (const objects::ObjectId id : gone) story_transports_.remove(id);
        std::vector<lua::CinematicStep> steps;
        story_transports_.service(battle_->frame(), l1_clip_frames(), steps);  // L1 systems: Land / Takeoff clip lengths
        for (const lua::CinematicStep& st : steps) {
            l1_transport_step(st);  // L1 systems: Land / Takeoff playback (sim animation)
            if (st.kind == lua::CinematicStep::Kind::Destroy)
                if (const objects::ObjectHandle th = store.find(st.id); th && store.alive(th)) tm->destroy(th);
        }
    }
}
// --- end L1/S4 wave 2a ---

// --- fog follow-up (campaign_battles.hpp): fog for the tactical story, station special weapon, ENABLE_FOW ---
void CampaignBattles::story_fog_start(StoryBattleStart& st) {
    // STORY_FOG_POSITION_REVEAL / STORY_FOG_OBJECT_REVEAL (legacy docs/re/FOG_OF_WAR.md §6.6): "not fogged" for the plot's player,
    // force 0 (both fire at once for non-human plot players and while the fog is off, as in the original).
    st.fog_point_visible = [this](int32_t player, double x, double y, double) {
        return battle_ && !battle_->fog_point_fogged(player, static_cast<float>(x), static_cast<float>(y), false);
    };
    st.fog_object_visible = [this](int32_t player, int32_t id) { return battle_ && !battle_->fog_object_hidden(player, id, false); };
}

void CampaignBattles::story_fog_begin() {
#ifdef ALAMO_LUA_HAVE_FOG
    // L1: FogOfWar.* / Undo_Reveal of the tactical story VMs on the battle's fog (null when BattleConfig::fog is off); the
    // fog hooks come from the one wiring (story_bridge_begin).
    story_fog_.fog = nullptr;
    if (battle_) battle_->bind_script_fog(story_fog_);  // ref3 t06
    // modc t32 review: inside setup (the early object bridge) ++fought_ has not run yet; the epoch is this battle's number
    // either way, so a reveal made by a map object's Base_Definitions can be undone later in the battle.
    story_fog_.epoch = fought_ + (bridge_before_spawn_ ? 1u : 0u);
    story_fog_.cells.clear();
    story_hooks_.fog = &story_fog_;
#endif
}

void CampaignBattles::story_fog_reward(bool has_param, int32_t value) {
    if (battle_ && battle_->fog_reward_enable(has_param, value)) return;  // ref3 t06
    // No battle running (or its fog off): the carried global flags, same rule as FogOfWar::reward_enable_fow.
    if (!has_param) {
        fog_active_ = false;
    } else {
        fog_active_ = value != 0;
        fog_render_ = value != 0;
    }
}
// --- end fog follow-up ---

// --- tactical ENABLE_VICTORY / VICTORY rewards -> the running battle's victory monitor ---
void CampaignBattles::story_victory_enable(bool has_param, int32_t value) {
    if (battle_) battle_->reward_enable_victory(has_param, value);
}

void CampaignBattles::story_victory(const std::string& faction, bool short_silent) {
    if (!battle_) return;
    GalacticMode* g = host_->galactic_mode();
    const int32_t player = g && g->sim() ? g->sim()->player_of_faction(faction) : galactic::kNoPlayer;
    if (player < 0) {  // 0x462b70: nothing else happens (the holds stay)
        log_.push_back("Unable to find faction " + faction + " to force victory");
        return;
    }
    battle_->reward_victory(player, short_silent);
}
// --- end story t09 ---

// --- tactical story rewards on the running battle (legacy docs/re/STORY_REWARDS_GALACTIC.md §4) ---
void CampaignBattles::story_sync_switches(const StorySession& s) {
    GalacticMode* g = host_->galactic_mode();
    if (!battle_ || !g || !g->sim()) return;
    for (size_t p = 0; p < g->sim()->players().size(); ++p) {
        battle_->set_reinforcements_off(static_cast<int32_t>(p), !s.reinforcements_enabled(static_cast<int32_t>(p)));
        battle_->set_retreat_off(static_cast<int32_t>(p), !s.retreat_enabled(static_cast<int32_t>(p)));
    }
}

void CampaignBattles::story_tactical_reward(const std::string& type, const std::vector<std::string>& params) {
    TacticalMode* tm = host_->tactical();
    GalacticMode* g = host_->galactic_mode();
    if (!battle_ || !tm || !g || !g->sim()) return;
    const auto text = [&params](size_t i) { return i < params.size() ? std::string(ascii_trim(params[i])) : std::string(); };
    if (type == "BOMBARD_DELAY") {
        const std::string p1 = text(0);
        if (p1.empty()) log_.push_back("BOMBARD_DELAY takes one parameter.");
        else battle_->reward_bombard_delay(static_cast<float>(std::atof(p1.c_str())));
        return;
    }
    const std::string p1 = text(0), p2 = text(1), p3 = text(2);
    if (p1.empty()) return;
    // mcx6 (STORY_REWARDS_GALACTIC §1.11 - §1.13, §1.20); the story session checked the required parameters.
    if (type == "FORCE_RETREAT") {
        const int32_t player = g->sim()->player_of_faction(p1);
        if (player < 0) return;
        if (battle_->reward_force_retreat(player, g->sim()->local_player())) log_.push_back("Force retreat of player " + p1);
        return;
    }
    if (type == "SET_SPAWN") {
        battle_->reward_set_spawn(*tm, host_->random().synced(), p1, static_cast<float>(std::atof(p2.c_str())));
        return;
    }
    const objects::TypeIndex t = catalog_->types().resolve_name(p1);
    if (t == objects::kNone) {
        if (type == "SET_HEALTH") log_.push_back("Can't find type " + ascii_upper(p1));
        else if (type == "DISABLE_SPECIAL_STRUCTURE") log_.push_back("Invalid structure " + p1 + " in DISABLE_SPECIAL_STRUCTURE");
        return;
    }
    if (type == "SET_HEALTH") {
        // P3 count: absent = 1, 0 = all, n = the first n, negative = 1.
        const int32_t c = p3.empty() ? 1 : std::atoi(p3.c_str());
        battle_->reward_set_health(*tm, t, std::atoi(p2.c_str()), c < 0 ? 1 : c);
        return;
    }
    if (type == "DISABLE_SPECIAL_STRUCTURE") {
        if (battle_->reward_disable_special_structure(*tm, t, std::atoi(p2.c_str()) != 0) == 0)
            log_.push_back("Invalid structure " + p1 + " in DISABLE_SPECIAL_STRUCTURE");
        return;
    }
    if (type == "DESTROY_OBJECT") {
        if (!battle_->reward_destroy_object(*tm, t)) log_.push_back("Unable to find object " + p1 + " to destroy");
    } else if (type == "CHANGE_OWNER") {
        const int32_t player = p2.empty() ? -1 : g->sim()->player_of_faction(p2);
        if (player < 0) return;
        battle_->reward_change_owner(*tm, t, player, p3.empty() ? 1 : std::atoi(p3.c_str()));
    }
}
// --- end STY1 t06 ---

// --- L1/S4 wave 2b: story-forced battles. Each new StorySession::linked_tactical() entry (a LINK_TACTICAL reward) is
// parsed (parse_link_tactical, BT §2.9.1), written as the linked-battle record (queue_linked, 0x28bd70: refused while a
// record waits) and started at once (start_linked_record, 0x28f590). Entries left after a start wait for a
// later hook (the battle is pending). ---
namespace {
std::string trimmed_text(std::string_view v) {
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
    return std::string(v);
}
// [port] a reward bool: an integer (atoi != 0) or TRUE / YES; empty = the default.
bool reward_bool(const std::string& v, bool def) {
    if (v.empty()) return def;
    if (ascii_iequals(v, "TRUE") || ascii_iequals(v, "YES")) return true;
    return std::atoi(v.c_str()) != 0;
}
}  // namespace

// BT §2.9.1: P1 planet (map name or planet type name), P2 SPACE / GROUND (a word the keyword map lacks, as LAND, is land;
// EITHER is refused), P3 attacker faction, P4 map, P5 defender faction (P1-P5 non-empty, else silently nothing), P6 forced
// type, P7 plots, P8 sandbox, P9 arrival (default 1), P10 / P11 presentation, P12 resolution (RETREAT_PLAYER / RETREAT_AI /
// DESTROY_AI; empty or unknown = DESTROY_AI, unknown logged), P13 banner (default on), P14 flagship split (default on).
bool CampaignBattles::parse_link_tactical(const std::vector<std::string>& params, LinkedRecord& out, std::string& why) {
    why.clear();
    GalacticMode* g = host_->galactic_mode();
    if (!g || !g->sim()) return false;
    const galactic::GalacticSim& gs = *g->sim();
    auto param = [&params](size_t i) { return i < params.size() ? trimmed_text(params[i]) : std::string(); };
    for (size_t i = 0; i < 5; ++i)
        if (param(i).empty()) return false;
    PlanetIndex planet = kInvalidPlanet;
    const auto& names = gs.map().planets.name;
    for (PlanetIndex i = 0; i < gs.planets().size() && planet == kInvalidPlanet; ++i) {
        const uint32_t ty = gs.planets()[i].type;
        if ((i < names.size() && ascii_iequals(names[i], params[0])) ||
            (ty < gs.rules().types.size() && ascii_iequals(gs.rules().types[ty].name, params[0])))
            planet = i;
    }
    const int32_t attacker = gs.player_of_faction(params[2]);
    const std::string mode = param(1);
    if (planet == kInvalidPlanet || attacker < 0 || ascii_iequals(mode, "EITHER")) {
        why = "planet / mode / attacker invalid";
        return false;
    }
    out = LinkedRecord{};
    out.kind = ascii_iequals(mode, "SPACE") ? galactic::ConflictKind::Space : galactic::ConflictKind::Land;
    out.planet = planet;
    out.attacker = attacker;
    out.map = param(3);
    out.defender = param(4);
    if (const std::string t = param(5); !t.empty())  // P6: unknown type = none
        for (uint32_t i = 0; i < gs.rules().types.size() && out.forced_type == galactic::kNoIndex; ++i)
            if (ascii_iequals(gs.rules().types[i].name, t)) out.forced_type = i;
    out.plots = param(6);
    out.sandbox = std::atoi(param(7).c_str()) != 0;
    if (const std::string v = param(8); !v.empty()) out.arrival = std::atoi(v.c_str());
    out.presentation_a = reward_bool(param(9), false);
    out.presentation_b = reward_bool(param(10), false);
    if (const std::string v = param(11); !v.empty()) {
        if (ascii_iequals(v, "RETREAT_PLAYER")) out.resolution = galactic::LinkedResolution::RetreatPlayer;
        else if (ascii_iequals(v, "RETREAT_AI")) out.resolution = galactic::LinkedResolution::RetreatAi;
        else if (ascii_iequals(v, "DESTROY_AI")) out.resolution = galactic::LinkedResolution::DestroyAi;
        else log_.push_back("story: LINK_TACTICAL " + params[0] + ": Unknown resolution " + v);  // 0 -> 3
    }
    out.banner = reward_bool(param(12), true);
    out.flagship_split = reward_bool(param(13), true);
    return true;
}

void CampaignBattles::story_linked(SimHost& host) {
    StorySession* s = host.story();
    if (!s || !cm_) return;
    const std::vector<StoryLinkedTactical>& linked = s->linked_tactical();
    for (; story_linked_ < linked.size() && !pending_; ++story_linked_) {
        const StoryLinkedTactical& l = linked[story_linked_];
        LinkedRecord rec;
        std::string why;
        const std::string name = l.params.empty() ? std::string() : l.params[0];
        if (!parse_link_tactical(l.params, rec, why)) {
            if (!why.empty()) log_.push_back("story: LINK_TACTICAL " + name + " not started (" + why + ")");
            continue;
        }
        if (!queue_linked(std::move(rec))) {
            log_.push_back("story: LINK_TACTICAL " + name + " not started (a linked battle record waits)");
            continue;
        }
        lk_.source = "story: LINK_TACTICAL " + name;
        start_linked_record();  // the reward handler's 0x28f590 (the galaxy is the current mode)
    }
}

// the last-invade vector from the landings the story routed (STORY_LAND_ON / DEPLOY sources): a human player's
// UnitsLanded = the last `value` surface units of that player at the planet [port: StorySession's own mapping].
void CampaignBattles::story_landings(SimHost& host) {
    StorySession* s = host.story();
    GalacticMode* g = host.galactic_mode();
    if (!s || !g || !g->sim()) return;
    const galactic::GalacticSim& gs = *g->sim();
    const std::vector<StoryTrigger>& tr = s->triggers();
    if (lk_.triggers_seen > tr.size()) lk_.triggers_seen = tr.size();  // another session
    for (; lk_.triggers_seen < tr.size(); ++lk_.triggers_seen) {
        const galactic::GalacticEvent& e = tr[static_cast<size_t>(lk_.triggers_seen)].event;
        if (e.kind != galactic::GalacticEventKind::UnitsLanded || e.value <= 0 || e.planet >= gs.planets().size() || e.player < 0 ||
            static_cast<size_t>(e.player) >= gs.players().size() || !gs.players()[static_cast<size_t>(e.player)].human)
            continue;
        std::vector<objects::ObjectHandle> mine;
        for (const objects::ObjectHandle u : gs.planets()[e.planet].surface)
            if (gs.store().alive(u) && gs.store().owner(u) == e.player) mine.push_back(u);
        const size_t k = std::min(mine.size(), static_cast<size_t>(e.value));
        lk_.last_invade.assign(mine.end() - static_cast<std::ptrdiff_t>(k), mine.end());
    }
}
// --- end L1/S4 wave 2b ---

#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
// a1j t07 (A1_READINGS §38): the parent galaxy of the battle's AI scripts. Target = the battle's conflict planet (0x28a7a0 ->
// 0x28aa50: the parent's head conflict; a map battle has none). Releases (0x6147d0 [H]) draw on the player's land credit
// transfer: amount < 0 or not below what is left (saved - released) = all of it; Add_Credits with aiGain 0 (no
// Credit_Multiplier); released += amount, capped at saved. [port] A player without a transfer releases nothing.
// #752: none in a skirmish battle. Retail evaluates only in a tactical mode spawned from a campaign (elsewhere the call
// warns, bind_players.cpp g_evaluate_in_galactic_context [H]); the port's skirmish galaxy is not a parent galaxy.
void CampaignBattles::galactic_context_begin(ModeKind kind) {
    if (!ai_ || !opt_.tactical_ai || !opt_.galactic_resolver || opt_.battle.skirmish) return;
    const ai::TokenResolver* res = opt_.galactic_resolver();
    GalacticMode* g = host_->galactic_mode();
    if (!res || !g || !g->sim()) return;
    galactic::GalacticSim* gs = g->sim();
    lua::TacticalGalacticContext c;
    c.source.equations = opt_.tactical_ai->equations;
    c.source.resolver = res;
    const PlanetIndex planet = pending_req_.info.planet;
    c.target = !direct_ && planet < gs->planets().size() ? static_cast<int32_t>(planet) : -1;
    c.land = kind == ModeKind::Land;
    if (opt_.has_galactic_ai) {
        c.has_galactic_ai = opt_.has_galactic_ai;
    } else {
        c.has_galactic_ai = [gs](int32_t p) { return p >= 0 && static_cast<size_t>(p) < gs->players().size() && gs->players()[static_cast<size_t>(p)].ai; };
    }
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    c.release_credits = ai_->lane_release_credits([this, gs](int32_t p, double amount) {  // #634: a batch write with the AI lane on
        galactic::econ::CreditAccount* acct = gs->credit_account(p);
        if (!acct) return;
        for (CreditTransfer& ct : credits_) {
            if (ct.player != p) continue;
            const float left = ct.state.saved - ct.state.released;
            float a = static_cast<float>(amount);
            if (a < 0.0f || left <= a) a = left;
            galactic::econ::add_credits(*acct, a, false, 1.0f);
            ct.state.released = std::min(a + ct.state.released, ct.state.saved);
            return;
        }
    });
#endif
    ai_->world().player_world().set_tactical_galactic(std::move(c));
}
#endif

std::function<uint32_t(objects::ObjectId, uint8_t)> CampaignBattles::l1_clip_frames() {
    return [this](objects::ObjectId id, uint8_t anim) {
        TacticalMode* tm = host_->tactical();
        return (battle_ && tm) ? battle_->anim_clip_frames(*tm, id, anim) : 0u;
    };
}

void CampaignBattles::l1_transport_step(const lua::CinematicStep& st) {
    TacticalMode* tm = host_->tactical();
    if (!battle_ || !tm) return;
    if (st.kind == lua::CinematicStep::Kind::PlayLand)
        battle_->play_clip(*tm, st.id, lua::kAnimLand, st.start_fraction, st.speed, host_->frame());
    else if (st.kind == lua::CinematicStep::Kind::PlayTakeoff)
        battle_->play_clip(*tm, st.id, lua::kAnimTakeoff, st.start_fraction, st.speed, host_->frame());
}
// --- end L1 systems ---
#endif

// --- Int-final: the hosts' tactical-systems data (campaign_battles.hpp load_tactical_systems) ---
void load_tactical_systems(const FileProvider& provider, const galactic::GalacticRules& rules, const data::GameConstants* constants,
                           CampaignBattleOptions& opt, const std::function<int32_t(std::string_view)>& speech_frames) {
    opt.retreat_increment_frames = load_retreat_increments(rules);
    opt.retreat_flight_increments = load_retreat_flight_increments(rules);
    opt.l1_factions = load_l1_factions(rules);
    if (constants) opt.l1_constants = load_l1_constants(*constants);
    auto wd = std::make_shared<tactical::combat::WeatherData>();
    opt.weather = (tactical::combat::load_weather_data(provider, *wd) && !wd->scenarios.empty()) ? std::move(wd) : nullptr;
    auto hc = std::make_shared<tactical::combat::HeroClashData>();  // s78n t06
    if (tactical::combat::load_hero_clash_data(provider, *hc) && !hc->entries.empty()) {
        // #655: the conversation lines' hold, only read when an entry plays conversations (AotR / AotCW turn it on)
        const bool talks = std::any_of(hc->entries.begin(), hc->entries.end(), [](const auto& e) { return e.play_conversation; });
        if (talks && speech_frames)
            for (size_t i = 0; i < tactical::combat::kClashConversationLines; ++i)
                hc->line_frames[i] = speech_frames(tactical::combat::kClashConversationEvents[i]);
        opt.hero_clash = std::move(hc);
    } else {
        opt.hero_clash = nullptr;
    }
}
// --- end Int-final ---

// ---- [port] galactic AI stand-in ----

void CampaignAggressor::operator()(SimHost& host, uint8_t player, uint64_t) const {
    GalacticMode* g = host.galactic_mode();
    if (!g || !g->sim() || host.modes().top() != g || g->paused()) return;
    galactic::GalacticSim& gs = *g->sim();
    const int32_t p = player;
    if (static_cast<size_t>(p) >= gs.players().size() || p == gs.neutral_player()) return;
    const uint32_t f = gs.players()[static_cast<size_t>(p)].faction;
    if (f >= gs.rules().factions.size() || !gs.rules().factions[f].is_playable) return;
    const uint32_t per = period ? period : 1;
    if (static_cast<uint32_t>(gs.frame()) % per != (static_cast<uint32_t>(p) * 97u) % per) return;
    const auto& store = gs.store();
    const auto& types = gs.rules().types;
    // Invade from orbit where the planet is held by a hostile player and nothing is queued there.
    for (uint32_t fi = 0; fi < gs.fleets().size(); ++fi) {
        const galactic::FleetState& fl = gs.fleets()[fi];
        if (!fl.alive || fl.owner != p || fl.moving || fl.planet == kInvalidPlanet) continue;
        const galactic::PlanetState& pl = gs.planets()[fl.planet];
        if (pl.in_battle || pl.owner == p || pl.owner < 0 || !gs.is_hostile(pl.owner, p)) continue;
        bool ground = false;
        for (objects::ObjectHandle m : fl.contents)
            ground = ground || (store.alive(m) && types[store.type(m)].kind == galactic::UnitKind::GroundUnit);
        if (ground) {
            gs.invade(p, fl.planet, {});
            return;
        }
    }
    // Move the first idle combat fleet to the nearest hostile planet.
    for (uint32_t fi = 0; fi < gs.fleets().size(); ++fi) {
        const galactic::FleetState& fl = gs.fleets()[fi];
        if (!fl.alive || fl.owner != p || fl.moving || fl.planet == kInvalidPlanet) continue;
        bool combat = false;
        for (objects::ObjectHandle m : fl.contents)
            combat = combat || (store.alive(m) && types[store.type(m)].ai_combat_power > 0.0f && types[store.type(m)].hyperspace);
        if (!combat) continue;
        const galactic::PlanetGraph& graph = gs.graph();
        std::vector<uint8_t> seen(gs.planets().size(), 0);
        std::vector<PlanetIndex> frontier{fl.planet};
        seen[fl.planet] = 1;
        for (size_t h = 0; h < frontier.size(); ++h) {
            const PlanetIndex at = frontier[h];
            for (uint32_t e = graph.edge_begin(at); e < graph.edge_end(at); ++e) {
                const PlanetIndex nb = graph.neighbour(e);
                if (nb >= seen.size() || seen[nb]) continue;
                seen[nb] = 1;
                const galactic::PlanetState& q = gs.planets()[nb];
                if (q.is_planet && !q.in_battle && q.owner >= 0 && gs.is_hostile(q.owner, p)) {
                    // Ground units on the origin's surface ride along (all but the first one) to invade later.
                    std::vector<objects::ObjectHandle> ride;
                    bool kept = false;
                    for (objects::ObjectHandle u : gs.planets()[fl.planet].surface) {
                        if (!store.alive(u) || store.owner(u) != p) continue;
                        if (!kept) kept = true;
                        else ride.push_back(u);
                    }
                    const PlanetIndex from = fl.planet;
                    if (!ride.empty()) gs.launch_units(p, from, ride);
                    // launch_units may have reallocated the fleet table: look the fleet up again.
                    if (fi < gs.fleets().size() && gs.fleets()[fi].alive) gs.move_fleet(p, fi, nb);
                    return;
                }
                frontier.push_back(nb);
            }
        }
        return;  // only the first idle combat fleet moves per turn
    }
}

}  // namespace alamo::sim
