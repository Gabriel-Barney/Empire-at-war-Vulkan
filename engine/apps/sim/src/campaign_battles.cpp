#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/sim/battle_handoff.hpp"
#include <algorithm>
#include <cstdlib>

#include "alamo/core/ascii.hpp"
#include "alamo/core/crc_dump.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/jobs/job_system.hpp"  // #109: the battle setup's background job
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/battle_tables.hpp"
#include "alamo/sim/campaign_missions.hpp"
#include "alamo/sim/l1_loaders.hpp"
#include "alamo/sim/sim_anim.hpp"  // L1/S4 wave 2a story hookup (SimAnimation::world)
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/ai/ai_lua_runtime.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "save_io.hpp"  // N1 stage 2
#include "alamo/sim/battle_object_bridge.hpp"  // ref2 t04
#include "alamo/sim/battle_script_hooks.hpp"  // #815
#include "alamo/lua/object_bridge.hpp"  // script_bridges
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

// --- battle host (BT pass): the story-block gate in front of the ConflictManager (campaign_battles.hpp) ---
class CampaignBattles::ConflictGate final : public galactic::ConflictHooks {
public:
    explicit ConflictGate(CampaignBattles& b) : b_(&b) {}
    void on_space_conflict(PlanetIndex planet, int32_t attacker) override { b_->cm_->on_space_conflict(planet, attacker); }
    bool on_invade(int32_t attacker, PlanetIndex planet, std::span<const objects::ObjectHandle> units) override {
        b_->missions_->invaded(attacker, units);
        return b_->cm_->on_invade(attacker, planet, units);
    }
    void on_relation(int32_t a, int32_t b, galactic::Relation r) override { if (b_->battle_) b_->battle_->set_relation(a, b, r); }
    bool in_queued_conflict(int32_t player) const override { return b_->missions_->in_queued_conflict(player); }
    void on_service_tail() override {
        if (b_->missions_->holds_conflicts()) return;
        b_->cm_->on_service_tail();
    }

private:
    CampaignBattles* b_;
};

// --- end battle host ---

CampaignBattles::MapLoader CampaignBattles::file_map_loader(const FileProvider& files) {
    const FileProvider* f = &files;
    return [f](const std::string& name, terrain::MapData& out) { return terrain::load_map(*f, name, out); };
}

CampaignBattles::CampaignBattles(SimHost& host, const galactic::ConflictRules& rules, const BattleCatalog& catalog,
                                 MapLoader loader, CampaignBattleOptions options)
    : host_(&host), rules_(&rules), catalog_(&catalog), loader_(std::move(loader)), opt_(options) {}

CampaignBattles::~CampaignBattles() {
    if (lua_close_wait_) lua_close_wait_();
    galactic_context_end();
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
    if (story_fog_session_ && story_fog_session_ == host_->story()) {
        story_fog_session_->set_enable_fow_hook({});  // fog follow-up
        story_fog_session_->set_weather_objective_hook({});  // #1347
        story_fog_session_->set_victory_hooks({}, {});  // story t09
        story_fog_session_->set_tactical_reward_hook({});  // STY1 t06
        story_fog_session_->set_raid_test({});
    }
}

bool CampaignBattles::script_hidden(objects::ObjectId id) const {
    // #1171 (docs/re/HYPERSPACE_IN.md): the hyperspace arrival hides a ship through the same model switch as Lua Hide.
    if (battle_ && battle_->arrival_hidden(id)) return true;
    if (!battle_ || !story_bridge_) return false;
    const lua::ScriptObjectState* s = story_bridge_->find_state(id);
    return s && s->hidden;
}

// The battle's Lua object bridges the presentation reads: the script bridge (story VMs and object scripts), then the
// tactical AI's when it is another one. Empty without a battle.
std::vector<const lua::ObjectBridge*> CampaignBattles::script_bridges() const {
    std::vector<const lua::ObjectBridge*> out;
    if (!battle_) return out;
    if (story_bridge_) out.push_back(story_bridge_.get());
    if (ai_) {
        const lua::ObjectBridge* ab = &ai_->world().object_bridge();
        if (std::find(out.begin(), out.end(), ab) == out.end()) out.push_back(ab);
    }
    return out;
}

lua::BridgeHookSets CampaignBattles::script_hook_sets() const {
    lua::BridgeHookSets out;
    for (const lua::ObjectBridge* b : script_bridges()) out.objects.push_back(b);
    if (battle_) {
        out.hooks.push_back(&story_hooks_);
    }
    return out;
}

std::span<const std::string> CampaignBattles::hidden_sub_objects(objects::ObjectId id) const {
    // script_bridges() order without its vector (the render builder asks per object per frame).
    if (!battle_) return {};
    const lua::ObjectBridge* ai_bridge = ai_ ? &ai_->world().object_bridge() : nullptr;
    const lua::ObjectBridge* story_b = story_bridge_.get();
    const auto ask = [&](const lua::ObjectBridge* b) -> std::span<const std::string> {
        if (b == ai_bridge) return ai_->hidden_sub_objects(id);  // #634: the AI's published copy with the lane on
        return b->hidden_sub_objects(id);
    };
    if (story_b)
        if (const std::span<const std::string> v = ask(story_b); !v.empty()) return v;
    if (ai_bridge && ai_bridge != story_b)
        if (const std::span<const std::string> v = ask(ai_bridge); !v.empty()) return v;
    return {};
}

bool CampaignBattles::end_cinematic_hidden(objects::ObjectId id) const {
    // The bridge whose unit control applies the suspension (story_bridge_begin), so the hide is what the sim suspended.
    if (!battle_ || !story_bridge_) return false;
    const lua::ScriptObjectState* s = story_bridge_->find_state(id);
    return s && s->end_cinematic_suspended;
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
    missions_ = std::make_unique<CampaignMissions>(*g->sim(), *cm_, *rules_, log_, [this] { return battle_ || pending_; });
    gate_ = std::make_unique<ConflictGate>(*this);  // BT §1.4 step 2: the manager runs unless the story block holds
    g->sim()->set_conflict_hooks(gate_.get());
    // BT §1.6 story lock: a locked human-involved conflict is fought. Source: the running story
    // (StorySession::autoresolve_locked); unlocked = the ConflictConfig answer (same as no decide callback).
    // mcx4 t07 (MCX4_RE_ANSWERS_GALACTIC Q7.4 / Q7.6): the story lock when a story runs, else the campaign's
    // Is_Autoresolve_Allowed; ConflictManager::autoresolve_locked adds the story campaign's exclusion pairs.
    cm_->story_lock = [this](const galactic::ConflictInfo& c) {
        if (const StorySession* s = host_->story()) return s->autoresolve_locked(c.planet);
        const GalacticMode* gm = host_->galactic_mode();
        return gm && gm->sim() && gm->sim()->campaign_autoresolve_disabled();
    };
    cm_->decide = [this](const galactic::ConflictInfo& c) {
        return cm_->autoresolve_locked(c) ? galactic::BattleChoice::Fight : cm_->config().human_choice;
    };
    // mcx6 t03 (legacy docs/re/STORY.md §5 "Battle composition"): the space decide state of a conflict the local player takes part in
    // records the orbit's Ship_Class lists for WIN/LOSE_BATTLES (retail 0x2b92e0 -> 0x449f10).
    cm_->on_space_decide = [this](const galactic::ConflictInfo& c) {
        if (StorySession* s = host_->story()) s->record_battle_composition(c.planet);
    };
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
    host_->set_before_commands([this](SimHost& h) {  // the AI lane's batches due this frame
        if (ai_) ai_->apply_lane_batch(h.frame());
    });
    register_crcs(host_->crc_registry());  // the CRC chunks, in registration order
    // S10-int: ability commands (40 / 43 / 57 / 58) of the running battle at the command phase.
    const auto commands = [this](SimHost& h, uint8_t player, const commands::EventData& ev) {
        TacticalMode* tm = h.tactical();
        if (!battle_ || !tm || pending_) return commands::RejectReason::Unhandled;
        return battle_->handle_command(*tm, player, ev, h.random().synced());
    };
    // Object scripts can order either side, including human units. With an AI host,
    // keep its object-goal follows in sync (including the #1605 attract controller).
    const auto script_orders = [this](SimHost& h, uint8_t player, const commands::EventData& ev) {
        TacticalMode* tm = h.tactical();
        if (!battle_ || !tm || pending_ || !TacticalBattle::is_script_order(ev)) return commands::RejectReason::Unhandled;
        return ai_ ? ai_->script_order(player, ev) : battle_->script_order(*tm, player, ev, h.random().synced());
    };
    host_->set_tactical_command_hook(commands, script_orders);
    // q6 (COMMANDS §2.4.1): Select All in the running battle: TEAM members, garrisoned units and a retreating side are
    // skipped (TacticalBattle::select_all_entry), a container brings its members; only objects whose selection flag is
    // set (Set_Selectable, the tactical bridge's script state: unset = selectable) enter.
    host_->set_select_all_hook([this](SimHost& h, uint8_t, objects::ObjectHandle o, std::vector<objects::ObjectId>& members) {
        TacticalMode* tm = h.tactical();
        if (!battle_ || !tm || pending_) return true;
        const objects::ObjectStore& st = tm->primary();
        auto flag = [this](objects::ObjectId id) {
            const lua::ScriptObjectState* s = story_bridge_ ? story_bridge_->find_state(id) : nullptr;
            return !s || s->selectable != 0;
        };
        const objects::ObjectId id = st.id(o);
        if (!flag(id) || !battle_->select_all_entry(id, st.owner(o), members)) return false;
        members.erase(std::remove_if(members.begin(), members.end(), [&](objects::ObjectId m) { return !flag(m); }), members.end());
        return true;
    });
    // Int-final: galactic SpecialAbility commands GalacticSim leaves unhandled (kind 6 = the corruption choice).
    host_->set_galactic_command_hook([this](SimHost&, uint8_t player, const commands::EventData& ev) {
        if (ev.type() == commands::EventType::ResumeGame) return resume_game(player, ev);  // battle host: TACTICAL_GAPS §4.11
        return missions_->corruption_command(player, ev);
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
    w.u32(kBattlesSaveVersion);
    w.u32(fought_).boolean(fog_active_).boolean(fog_render_).boolean(ar_requested_).boolean(direct_);
    missions_->write_last_corruption(w);
    w.u32(static_cast<uint32_t>(log_.size()));
    for (const std::string& l : log_) w.str(l);
    missions_->write_corruption(w);
    w.u32(static_cast<uint32_t>(ai_log_.size()));
    for (const std::string& l : ai_log_) w.str(l);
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
    missions_->write_linked(w);  // v3
}

bool CampaignBattles::read_state(ByteReader& r) {
    if (!save_version_current("battles", r.u32(), {kBattlesSaveVersion})) return false;
    const uint32_t fought = r.u32();
    const bool fog_active = r.boolean(), fog_render = r.boolean(), ar_requested = r.boolean(), direct = r.boolean();
    CampaignMissions missions = *missions_;
    missions.read_last_corruption(r);
    std::vector<std::string> log(read_count(r));
    for (std::string& l : log) l = r.str();
    missions.read_corruption(r);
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
    missions.read_linked(r);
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
    log_ = std::move(log);
    *missions_ = std::move(missions);
    ai_log_ = std::move(ai_log);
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
    w.boolean(true);
    o.seq(credits_, [](auto& x, auto& c) { x(c.player, c.state.active, c.state.saved, c.state.released); });
    w.u64(static_cast<uint64_t>(upgrades_seen_));
    w.boolean(true);
    w.boolean(story_bridge_ != nullptr);
    if (story_bridge_) put_section(w, [this](ByteWriter& sub) { write_system(*story_bridge_, sub); });
    put_section(w, [this](ByteWriter& sub) { write_system(story_transports_, sub); });
    o(story_motion_, story_base_ids_);
    w.boolean(true).u32(story_fog_.epoch);
    put_section(w, [this](ByteWriter& sub) { write_system(story_fog_.cells, sub); });
}

bool CampaignBattles::read_battle_level(ByteReader& r) {
    if (r.u32() != kBattleLevelVersion || !r.ok() || !battle_) return false;
    save_io::In in(r);
    const bool has_credits = r.boolean();
    if (!has_credits) return false;
    std::vector<CreditTransfer> credits;
    in.seq(credits, [](auto& x, auto& c) { x(c.player, c.state.active, c.state.saved, c.state.released); });
    const uint64_t upgrades = r.u64();
    const bool has_story = r.boolean();
    if (!r.ok()) return false;
    if (!has_story) return false;
    const bool has_bridge = r.boolean();
    if (!r.ok() || has_bridge != (story_bridge_ != nullptr)) return false;
    const std::span<const uint8_t> bridge = has_bridge ? r.raw(r.u32()) : std::span<const uint8_t>{};
    const std::span<const uint8_t> transports = r.raw(r.u32());
    std::map<objects::ObjectId, uint8_t> motion;
    std::vector<objects::ObjectId> base_ids;
    in(motion, base_ids);
    const bool has_fog = r.boolean();
    if (!has_fog) return false;
    const uint32_t epoch = r.u32();
    const std::span<const uint8_t> cells = r.raw(r.u32());
    if (!r.ok() || !r.done() || upgrades > battle_->station_upgrades().size()) return false;
    lua::CinematicTransports tr;
    {
        ByteReader tr_r(transports);
        if (!read_system(tr, tr_r) || !tr_r.done()) return false;
    }
    lua::FogScriptCells fc;
    {
        ByteReader fc_r(cells);
        if (!read_system(fc, fc_r) || !fc_r.done()) return false;
    }
    if (story_bridge_) {  // read in place: the tactical story VMs hold this bridge
        ByteReader br(bridge);
        if (!read_system(*story_bridge_, br) || !br.done()) return false;
    }
    story_transports_ = std::move(tr);
    story_motion_ = std::move(motion);
    story_base_ids_ = std::move(base_ids);
    // No FogScriptCells::recount: the snapshots' counts are in the fog grids battle.fog loaded (fog_of_war.hpp N1 stage 2).
    story_fog_.epoch = epoch;
    story_fog_.cells = std::move(fc);
    credits_ = std::move(credits);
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
    if (missions_->linked_banner_up()) return missions_->linked_begin() ? commands::RejectReason::None : commands::RejectReason::NotAllowed;  // P13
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

void CampaignBattles::push_battle(SimHost& host) {
    // Start_Game(1|2): push the tactical mode over the galaxy (no RNG reseed), spawn the battle.
    pending_ = false;
    const ModeKind kind = BattleStartInputs::mode_for(pending_req_);
    GameMode& m = host.start_game(kind);
    GalacticMode* g = host.galactic_mode();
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
    BattleConfig bc = opt_.battle;
    bc.map_battle = direct_;  // start_map_battle: no branched-map discard
    bc.session_seed = host.session_seed();  // the services' counter-based streams
    if (opt_.tactical_ai) bc.order_interval = bc.reinforce_interval = 0;  // A1: the tactical AI orders and reinforces
    ai_prebuild(host, m, kind == ModeKind::Space);  // #109: start plan VMs immediately, before TacticalBattle ctor and setup
    BattleStartInputs start{*catalog_, *g->sim(), *rules_, pending_req_, bc, {fog_active_, fog_render_}, rebuilding_,
                            std::move(resume_pad_types_)};
    battle_ = start.create(host.parallel_for());
    upgrades_seen_ = 0;
    start.services(*battle_, opt_, jobs::make_background_start(host.jobs(), jobs::Priority::Critical));
    // the story's per-player switches (DISABLE_RETREAT / DISABLE_REINFORCEMENTS) are in place before the battle's first
    // update, as in a run that kept them from the previous tick (the battle itself does not save them; a load rebuilds it here).
    if (StorySession* st = host.story()) story_sync_switches(*st);
    battle_->set_arrival_hold([this] { return missions_->linked_presentation().hyperspace_hold; });  // story t12 (P9 == 2)
    start.bind_galaxy(*battle_);
    resume_pad_types_.clear();
    // modc t18 (OBJECT_SCRIPTS §1.3): the map's objects attach their scripts while setup spawns them, and the attach runs
    // Base_Definitions at once - the shipped Demo_Attract_Controller.lua calls Find_Player there, as the players exist in
    // the original by then - so the store's player world is bound before the spawn (story_begin binds it again together
    // with the object bridge). Object-script sessions only (off for base FoC games: no golden moves).
    if (ObjectScriptHost* scripts = host.object_scripts()) {
        scripts->set_player_world(m.primary(), script_players(host));
    }
    galactic_context_begin(kind);  // before the map objects' scripts start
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
    missions_->battle_started(pending_req_.info);  // before the story attaches its plots
    story_begin(host, m);  // L1/S4 wave 2a
    ai_begin(host, m);  // A1 stage 2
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
    if (pending_) {
        push_battle(host);
        return;
    }
    if (!battle_) {
        std::optional<CampaignMissions::StoryFeed> story;
        if (const StorySession* s = host.story()) story.emplace(s->linked_tactical(), s->triggers(), s->triggers_dropped());
        missions_->service(story);
        // BT §2.9.3: a linked battle is pushed in the hook that started it (the hook after its reward)
        if (pending_) push_battle(host);
        return;
    }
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
            if (StorySession* s = host.story()) s->planet_destroyed_in_battle(planet, tsw_owner, host.frame());
        }
    }
    // STATION_HANGARS_SOUND §1.2 step 6: selections and control groups follow an upgraded station (same tick).
    for (; upgrades_seen_ < battle_->station_upgrades().size(); ++upgrades_seen_)
        host.station_replaced(battle_->station_upgrades()[upgrades_seen_].old_station, battle_->station_upgrades()[upgrades_seen_].new_station);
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
    ai_update();  // A1 stage 2: the AI players' T7 slot of this frame [port: end of T5.battles, T6 is a stub]
    if (!battle_->finished()) return;
    settle_battle(host);
}

void CampaignBattles::settle_battle(SimHost& host) {
    BattleOutcome outcome{battle_->result(), battle_losses(*battle_, direct_ || opt_.battle.skirmish ? nullptr : host.galactic_mode()),
                          battle_->request().info, battle_->conclusion(), battle_->stats().bounty_by_player, ar_requested_};
    log_.push_back(battle_->summary(outcome.tactical));
    ar_requested_ = false;
    CampaignMissions::BattleEnd mission;
    BattleEndActions actions;
    actions.resolve = [&](const galactic::BattleResult& result, const galactic::ConflictManager::ReportLoss& report) {
        scoring_auto_resolve();  // settle earlier entries before the HUD auto-resolve
        host.scoring_reset_tactical_stats();
        ar_reset_sent_ = true;
        const int32_t winner = cm_->resolve_battle(result, report);
        log_.push_back("auto-resolve from tactical: winner " + std::to_string(winner));
        return winner;
    };
    actions.notify = [&](int32_t winner) {
        if (StorySession* s = host.story()) s->end_battle(winner, host.frame());  // L1/S4 wave 2a: VICTORY
        mission = missions_->battle_ended({.winner = winner, .direct = direct_, .story_applies = host.story() != nullptr});
        if (opt_.object_removed)  // battle host: every battle object leaves the mode (galactic AI survival learning)
            for (const TacticalBattle::RemovalRecord& r : battle_->removals()) opt_.object_removed(r.owner, r.object_type, r.original_type, r.survived);
        ai_end();  // A1 stage 2: plans released before the mode pops
    };
    actions.fog = [this]() -> std::optional<BattleFog> {
        if (const auto* fog = battle_->fog()) return BattleFog{fog->fow_active(), fog->render_option()};
        return std::nullopt;
    };
    actions.pop = [&] {
        if (opt_.battle_dropping) opt_.battle_dropping(*battle_);  // #50 t09: the last tick's presentation events
        remove_battle_chunks();  // N1 stage 2
        host.end_game_mode();
        galactic_context_end();
        battle_.reset();
        story_bridge_.reset();
        story_fog_.fog = nullptr;  // fog follow-up: the battle's fog is gone; old LuaFOWCells handles become no-ops
        story_fog_.cells.clear();
        if (GalacticMode* g = host.galactic_mode())
            for (CreditTransfer& ct : credits_)
                if (galactic::econ::CreditAccount* acct = g->sim()->credit_account(ct.player))
                    // 0x614a70 returns the leftover through Add_Credits with notify on (A2K_T10_CREDIT_NOTIFY_RE Q3) [H].
                    g->sim()->notify_ai_credits(ct.player, ai::tactical::end_land_battle_credits(*acct, ct.state, g->sim()->ai_credit_multiplier(ct.player)));
        credits_.clear();
    };
    actions.commit = [&](const galactic::BattleResult& result, bool auto_resolved) {
        // P4 sim: an auto-resolved battle was written back above. battle host: a corruption mission skips the normal write-back
        // and BattleWon / Lost (ConflictManager::finish_corruption_mission, TACTICAL_GAPS 4.8).
        if (direct_) {
            direct_ = false;  // start_map_battle: nothing to write back
        } else if (!auto_resolved) {
            if (mission.corruption) cm_->finish_corruption_mission(result);
            else cm_->finish_battle(result, mission.resolution);
        }
    };
    BattleWriteback{last_losses_, last_end_, fog_active_, fog_render_}.apply(std::move(outcome), actions);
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
    if (ai_) ai_->set_difficulty(player, difficulty);
}

bool CampaignBattles::change_owner(objects::ObjectHandle h, int32_t owner) {
    // S10-int: Lua Change_Owner on a tactical host (ObjectBridge::change_owner, L1/S4 ask).
    TacticalMode* tm = host_->tactical();
    if (!battle_ || !tm) return false;
    return battle_->script_change_owner(*tm, h, owner);  // OI host: non-battle objects too (store + trees)
}

// ---- CRC chunks (registered by attach) ----------------------------------------------------------------------------

void CampaignBattles::register_crcs(CrcRegistry& reg) const {
    cm_->register_crc(reg, "galactic.conflicts");
    reg.add("battle.state", [this](StateHasher& h) { hash_state(h); });  // the bodies are named members
    reg.add("battle.movement", [this](StateHasher& h) { hash_movement(h); });
    reg.add("battle.combat", [this](StateHasher& h) { hash_combat(h); });
    // S10-int: S9 state (abilities.objects + combat.ext), speed factors, particles / containers / dummies.
    reg.add("battle.abilities", [this](StateHasher& h) { hash_abilities(h); });
    if (opt_.tactical_ai)  // A1 stage 2 (opt-in: existing goldens keep their system list)
        reg.add("battle.ai", [this](StateHasher& h) { hash_ai(h); });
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
    h.u32(static_cast<uint32_t>(credits_.size()));
    for (const CreditTransfer& ct : credits_) {
        h.i32(ct.player);
        ct.state.hash(h);
    }
    missions_->hash(h);
}

void CampaignBattles::hash_movement(StateHasher& h) const {
    crc_presence(h, "battle", battle_ != nullptr);
    if (battle_) battle_->movement().hash_units(h);
}

void CampaignBattles::hash_combat(StateHasher& h) const {
    crc_presence(h, "battle", battle_ != nullptr);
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

void CampaignBattles::hash_ai(StateHasher& h) const {
    h.boolean(ai_ != nullptr);
    if (ai_) ai_->hash(h);
}

void CampaignBattles::story_load_map(galactic::BattleRequest& r) {
    StorySession* s = host_->story();
    if (!s) return;
    const bool space = r.info.kind == galactic::ConflictKind::Space;
    s->load_tactical_map(r.info.planet, space, host_->frame());
    const std::string map = s->take_tactical_map(space);
    if (map.empty()) return;
    log_.push_back("story: SET_TACTICAL_MAP " + map + " replaces " + r.map);
    r.map = map;
    r.story_map = true;  // the Mission load dialogs
}

// --- L1/S4 wave 2a story hookup (story_session.hpp "battle-host calls") ---
void CampaignBattles::story_begin(SimHost& host, GameMode& mode) {
    if (!bridge_before_spawn_) story_bridge_begin(host, mode);
    bridge_before_spawn_ = false;
    story_fog_.epoch = fought_;  // modc t32 review: the early bridge ran before ++fought_; the epoch is this battle's number
    StorySession* s = host.story();
    if (!s || !battle_ || !story_bridge_) return;
    StoryBattleStart st;
    st.request = &pending_req_;
    st.store = &mode.primary();
    st.bridge = story_bridge_.get();
    st.map_secondary_type = battle_->map_secondary_type();  // #1239
    story_fog_start(st);
    const CampaignMissions::CorruptionMission* corruption = missions_->running_corruption();
    if (corruption && !corruption->plots.empty()) st.plots_file = corruption->plots;  // S4 mission plots
    else if (!pending_req_.plots_file.empty()) st.plots_file = pending_req_.plots_file;  // #1886 story sweep
    std::vector<std::string> diag;
    s->begin_battle(st, host.frame(), &diag);
    for (std::string& d : diag) log_.push_back(std::move(d));
    if (corruption) s->set_corruption_mission(corruption->player, corruption->type);  // S4
}

lua::LuaPlayerWorld* CampaignBattles::script_players(SimHost& host) {
    StorySession* s = host.story();
    return s ? s->player_world() : host.object_script_players();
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
    if (opt_.animation) b.anim = &opt_.animation->world(mode);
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
        src.resume_hyperspace_in = [this] { missions_->resume_hyperspace_in(); };  // story t12
        // ref5 t04 (Get_Bribe_Cost, §2.8): -1 without a parent galactic mode (a skirmish).
        src.battle_planet_corruption = [this, h]() {
            auto* gm = h->galactic_mode();
            const PlanetIndex p = pending_req_.info.planet;
            if (!gm || !gm->sim() || p == kInvalidPlanet || p >= gm->sim()->planets().size()) return -1;
            return gm->sim()->corrupted(p) ? 1 : 0;
        };
        ai_script_hooks(src, host);
        src.fog_set_globals = [this](bool fow_active, bool render_option) {
            fog_active_ = fow_active;
            fog_render_ = render_option;
            if (battle_) battle_->set_fog_active(fow_active, render_option);  // battle host (fog agent ask): the battle's carried flags
        };
        BattleScriptHookSlots slots{b, story_hooks_};
        slots.fog = &story_fog_;
        wire_battle_script_hooks(scripts ? BattleVm::ObjectScripts : BattleVm::Story, std::move(src), slots);
        // Attract maps place hulls and issue scripted flybys on their own schedule. Keep their
        // presentation-only entry so a second flight cannot cross those reserved positions.
        if (battle_->space_demo()) story_hooks_.cinematic_hyperspace_in = {};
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
        if (pending_req_.info.kind == galactic::ConflictKind::Land) {
            for (const objects::ObjectHandle sh : pending_req_.structures)
                if (gst.exists(sh)) story_base_ids_.push_back(gst.id(sh));
        }
    }
    story_fog_begin();  // fog follow-up
    if (scripts) {  // q6: the object-script VMs share this bridge
        scripts->set_bridge(mode.primary(), &b);
        scripts->set_player_world(mode.primary(), script_players(host));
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
    // L1: FogOfWar.* / Undo_Reveal of the tactical story VMs on the battle's fog (null when BattleConfig::fog is off); the
    // fog hooks come from the one wiring (story_bridge_begin).
    story_fog_.fog = nullptr;
    if (battle_) battle_->bind_script_fog(story_fog_);  // ref3 t06
    // modc t32 review: inside setup (the early object bridge) ++fought_ has not run yet; the epoch is this battle's number
    // either way, so a reveal made by a map object's Base_Definitions can be undone later in the battle.
    story_fog_.epoch = fought_ + (bridge_before_spawn_ ? 1u : 0u);
    story_fog_.cells.clear();
    story_hooks_.fog = &story_fog_;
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
