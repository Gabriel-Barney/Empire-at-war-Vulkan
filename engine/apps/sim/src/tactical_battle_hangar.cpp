// Battle host side of the hangars, the skirmish station upgrade and the engine-loop requests. #882: the glue that
// writes battle state is BattleHangarWorks (battle_hangar_works.cpp); this file keeps the setup, the squadron spawn, the
// live adapter (TacticalBattleHangarHost) and the battle entries that forward to the works.
// (legacy docs/re/STATION_HANGARS_SOUND.md; engine/tactical/hangar: HangarSystem, EngineLoops, complete_station_upgrade).
//
//  * Setup: every battle type with SPAWN_SQUADRON gets a HangarDesc (Starting / Reserve_Spawned_Units_Tech_0..5,
//    Spawned_Squadron_Delay_Seconds, Is_Community_Property, station = DUMMY_STAR_BASE [port], DEPLOY_SQUAD through the
//    AbilitySystem); the spawn-list types, their members / team types and Next_Level_Base join the battle tables.
//  * Spawner creation: add_carrier(id, desc, frame, &rng) right after the unit's add_unit (attach order).
//  * Each tick after the combat tick and its events: HangarSystem::update, then the launch requests in order
//    (squadron: members at the bay origin with its facing, then the team container, spawned flag +0x3a2 |= 2; single
//    ship: rings r = 0 / 200 / 400 / 600 / 800 at 45 degree steps around the flyout point), bind_launch, the initial
//    order (escort: a guard of the carrier - a move to the carrier's position with the guard flag 0x02 and the
//    squadron's formation record {flags 0x02, goal object = the carrier}, so its auto targets are chased within
//    Guard_Chase_Range of the carrier, followed by the movement layer (object goal block); else a move to the flyout point), then
//    clear_requests().
//  * Removal: squadron container / single ship gone -> squadron_removed; carrier gone -> remove_carrier.
//  * Station upgrade (SpawnPurpose::StationUpgrade): spawn Next_Level_Base for S's owner at S, complete_station_upgrade,
//    tech +1 for the owner then each ally (battle-local [port]), S removed silently, the upgrade recorded for the host
//    (selection / control groups, announcement).
//  * Engine loops: mode_enter at creation, locomotor_service every SimpleSpace service (not fighters / squadrons),
//    engines offline / online from the ability events, remove on death / removal; the tick's requests are published
//    for the audio host (engine_loop_requests()). Land Walk-locomotor units get mode enter and walk_service;
//    HOLSTER_WEAPON heroes are attached before their mode enter and serviced every frame after the hangar services.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "tactical_battle_common.hpp"
#include "alamo/tactical/movement/special_locomotors.hpp"
#include "alamo/tactical/movement/unit_params.hpp"
#include "alamo/tactical/services/stream_rng.hpp"  // counter-based streams

namespace alamo::sim {

namespace th = alamo::tactical::hangar;

namespace {
std::string_view hg_trim(std::string_view s) { return ascii_trim(s); }
objects::BehaviorTypeId spawn_squadron_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("SPAWN_SQUADRON");
    return id;
}
objects::BehaviorTypeId star_base_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("DUMMY_STAR_BASE");
    return id;
}
bool hg_same(std::string_view a, std::string_view b) {
    return ascii_iequals(ascii_trim(a), ascii_trim(b));
}
// Starting / Reserve_Spawned_Units_Tech_0..5, one handle per tech slot.
constexpr const objects::ListTag* kStartingTech[] = {
    &objects::tags::Starting_Spawned_Units_Tech_0, &objects::tags::Starting_Spawned_Units_Tech_1,
    &objects::tags::Starting_Spawned_Units_Tech_2, &objects::tags::Starting_Spawned_Units_Tech_3,
    &objects::tags::Starting_Spawned_Units_Tech_4, &objects::tags::Starting_Spawned_Units_Tech_5};
constexpr const objects::ListTag* kReserveTech[] = {
    &objects::tags::Reserve_Spawned_Units_Tech_0, &objects::tags::Reserve_Spawned_Units_Tech_1,
    &objects::tags::Reserve_Spawned_Units_Tech_2, &objects::tags::Reserve_Spawned_Units_Tech_3,
    &objects::tags::Reserve_Spawned_Units_Tech_4, &objects::tags::Reserve_Spawned_Units_Tech_5};
static_assert(std::size(kStartingTech) == th::kTechSlots && std::size(kReserveTech) == th::kTechSlots);
}  // namespace

// #822: the live host of BattleHangarGlue (battle_hangar_glue.hpp): reads through the battle's own members. #882: also
// the BattleHangarWriteHost of BattleHangarWorks (battle_hangar_works.hpp); `mode` is the battle mode of the writes that
// spawn or kill (null for the hangar_rules() host, which never writes, and for the calls that need none).
class TacticalBattleHangarHost final : public BattleHangarWriteHost {
public:
    explicit TacticalBattleHangarHost(TacticalBattle& b, TacticalMode* mode = nullptr) : b_(&b), mode_(mode) {}

    const objects::GameObjectTypes& types() const override { return b_->catalog_->types(); }
    const objects::ListTag& buildable_list_tag() const override { return b_->buildable_list_tag(); }
    bool in_battle_tables(uint32_t type) const override {
        return std::find(b_->tables_state_.types_used.begin(), b_->tables_state_.types_used.end(), type) != b_->tables_state_.types_used.end();
    }
    HangarSkirmishOptions skirmish_options() const override {
        const BattleConfig::SkirmishOptions& o = b_->cfg_.skirmish_options;
        return HangarSkirmishOptions{b_->cfg_.skirmish, o.set, o.heroes, o.super_weapons};
    }
    int32_t tactical_price(objects::TypeIndex type) const override { return b_->tactical_price(type); }
    float build_time_multiplier() const override { return b_->catalog_->tactical_build_time_multiplier(); }
    int32_t max_build_queue() const override { return b_->galaxy_->rules().constants.max_build_queue; }
    std::string_view type_name(objects::TypeIndex type) const override {
        const auto& gt = b_->galaxy_->rules().types;
        return type < gt.size() ? std::string_view(gt[type].name) : std::string_view();
    }

    size_t player_count() const override { return b_->galaxy_->players().size(); }
    uint32_t faction(int32_t player) const override { return b_->galaxy_->players()[static_cast<size_t>(player)].faction; }
    std::string_view faction_name(uint32_t f) const override {
        const auto& fs = b_->galaxy_->rules().factions;
        return f < fs.size() ? std::string_view(fs[f].name) : std::string_view();
    }
    bool human(int32_t player) const override { return b_->galaxy_->players()[static_cast<size_t>(player)].human; }
    int32_t galactic_tech_level(int32_t player) const override {
        return static_cast<int32_t>(b_->galaxy_->players()[static_cast<size_t>(player)].tech_level);
    }
    int64_t galactic_built(int32_t player, uint32_t type) const override {
        int64_t n = 0;
        for (const auto& [bt, k] : b_->galaxy_->players()[static_cast<size_t>(player)].built)
            if (bt == type) n += k;
        return n;
    }
    int32_t tech_bonus(int32_t player) const override {
        const std::vector<int32_t>& t = b_->hg_.tech_bonus;
        return player >= 0 && static_cast<size_t>(player) < t.size() ? t[static_cast<size_t>(player)] : 0;
    }

    uint32_t battle_players() const override { return b_->bt_.player_count(); }
    bool allied(int32_t a, int32_t b) const override { return b_->bt_allied(a, b); }
    bool friendly(int32_t a, int32_t b) const override { return b_->combat_ && !b_->combat_->is_enemy(a, b); }
    void units(std::vector<std::pair<objects::ObjectId, bool>>& out) const override {
        out.clear();
        out.reserve(b_->units_.size());
        for (const TacticalBattle::Unit& u : b_->units_) out.emplace_back(u.id, u.alive && !u.retreated);
    }
    bool unit_live(objects::ObjectId id) const override {
        bool live = false;
        for (const TacticalBattle::Unit& u : b_->units_)
            if (u.id == id) live = u.alive && !u.retreated;
        return live;
    }
    uint32_t participants(int32_t player, uint32_t type) const override {
        uint32_t n = 0;
        for (const TacticalBattle::Participant& q : b_->parts_)
            if (q.owner == player && q.type == type && (q.in_reserve() || (q.deployed && q.alive > 0))) ++n;
        return n;
    }
    bool production_enabled() const override { return b_->production_enabled(); }
    const tactical::hangar::TacticalProduction* production() const override { return b_->production_.get(); }

    // --- BattleHangarWriteHost ---
    uint32_t frame() const override { return b_->frame_; }
    bool space() const override { return b_->space_; }
    float credits(int32_t player) const override { return b_->callbacks_.credits_get ? b_->callbacks_.credits_get(player) : 0.0f; }
    void add_credits(int32_t player, float delta) override {
        if (b_->callbacks_.credits_add) b_->callbacks_.credits_add(player, delta);
    }
    void refund_credits(int32_t player, float amount) override { b_->credits_add_notified(player, amount); }
    bool ai_build_time_multiplier(int32_t player, float& m) const override {
        if (static_cast<size_t>(player) >= b_->production_state_.ai_build_time_mult.size()) return false;
        m = b_->production_state_.ai_build_time_mult[static_cast<size_t>(player)];
        return true;
    }
    bool corruption_time_factor(int32_t player, float& f) const override {
        if (b_->cfg_.skirmish || !b_->galaxy_) return false;
        f = b_->galaxy_->tactical_corruption_multiplier(b_->req_.info.planet, player,
                                                        galactic::GalacticSim::TacticalCorruption::ProductionTime);
        return true;
    }
    void present(PresentationEventKind kind, int32_t player, objects::ObjectId builder, int32_t type, uint32_t order) override {
        b_->present(kind, player, builder, type, order);
    }
    void production_done(int32_t player, uint32_t type, bool to_pool) override { b_->hg_production_done(player, type, to_pool); }
    void track_upgrade(bool add, objects::ObjectHandle h, const objects::ObjectStore& st) override { b_->track_upgrade(add, h, st); }
    bool find_unit(objects::ObjectId id, UnitRef& out) const override {
        const TacticalBattle::Unit* u = b_->unit_by_id(id);
        if (!u) return false;
        out.h = u->h;
        out.type = u->type;
        out.live = u->alive && !u->retreated;
        return true;
    }
    objects::ObjectId spawn_unit(int32_t type, Vec3 pos, Vec3 facing, int32_t owner) override {
        return b_->oi_spawn_unit(*mode_, type, pos, facing, owner);
    }
    void add_upgrade_abilities(objects::ObjectId id, objects::TypeIndex type, int32_t owner, SimRng& rng) override {
        const std::vector<tc::ObjectId> none;
        b_->abilities_->add_container(id, b_->desc_of(static_cast<uint32_t>(type)), owner, none, b_->frame_, &rng);
    }
    void forget_ability_object(objects::ObjectId id) override {
        if (b_->abilities_ && b_->abilities_->has_object(id)) b_->abilities_->remove(id);
    }
    void kill_silently(objects::ObjectHandle h) override { b_->bt_kill_silently(*mode_, h); }
    void complete_station_upgrade(objects::ObjectId old_station, objects::ObjectId new_station) override {
        th::complete_station_upgrade(*b_->combat_, b_->hangars_.get(), old_station, new_station, b_->frame_);
    }

    // --- launches and spawns (#882 part 2) ---
    bool hangar_stream(uint32_t& session_seed) const override {
        if (!b_->services_.uses_stream(static_cast<uint32_t>(tactical::services::StreamId::Hangar))) return false;
        session_seed = b_->cfg_.session_seed;
        return true;
    }
    bool company_members(int32_t type, std::vector<int32_t>& members) const override { return b_->oi_company_members(type, members); }
    objects::ObjectId spawn_squadron(int32_t type, std::span<const int32_t> members, int32_t owner, Vec3 origin, Vec3 facing, bool launched,
                                     SimRng& rng, std::vector<objects::ObjectId>& ordered) override {
        return b_->hg_spawn_squadron(*mode_, type, members, owner, origin, facing, launched, rng, ordered);
    }
    void mark_hangar_spawned(objects::ObjectId id) override {
        if (TacticalBattle::Unit* u = b_->unit_by_id(id)) u->flags_3a2 = static_cast<uint8_t>(u->flags_3a2 | 2u);
    }
    bool unit_movable(objects::ObjectId id) const override {
        const TacticalBattle::Unit* u = b_->unit_by_id(id);
        return u && u->movable;
    }
    void unit_rows(std::vector<UnitRow>& out) const override {
        out.clear();
        out.reserve(b_->units_.size());
        for (const TacticalBattle::Unit& u : b_->units_) out.push_back(UnitRow{u.id, u.h, u.alive && !u.retreated});
    }
    void order_move(std::span<const objects::ObjectId> ids, Vec3 to, SimRng& rng) override {
        b_->exec_move(*mode_, ids, to.x, to.y, rng, mv::kNoFacing, false);
    }
    void order_guard(std::span<const objects::ObjectId> ids, Vec3 to, objects::ObjectId carrier, SimRng& rng) override {
        b_->exec_move(*mode_, ids, to.x, to.y, rng, mv::kNoFacing, false, mv::kMoveFlagGuardMove, false, carrier);
        b_->fighter_order(ids, mv::kMoveFlagGuardMove, Vec3{to.x, to.y, 0.0f}, carrier);
    }
    bool move_done(objects::ObjectId id) const override { return b_->hg_move_done(id); }
    bool spawn_off() const override { return b_->hangar_runtime_.hg_spawn_off; }

    // --- engine loops, holsters, Saber_Throw ---
    // SP5 (read old, write new): the per-unit inputs (which service, speed / hyperspace or moving) come from const reads,
    // gathered in parallel into per-unit slots.
    void engine_inputs(std::vector<EngineInput>& in) const override {
        const TacticalBattle& b = *b_;
        const auto n = static_cast<uint32_t>(b.units_.size());
        in.assign(n, EngineInput{});
        const auto fill = [&](uint32_t lo, uint32_t hi) {
            for (uint32_t i = lo; i < hi; ++i) {
                const TacticalBattle::Unit& u = b.units_[i];
                in[i].id = u.id;
                if (!u.alive || u.retreated) continue;
                if (b.hg_engine_unit(u)) {
                    in[i].kind = 1;
                    in[i].flag = b.l1_.departing(u.id);
                    in[i].speed = b.movement_->view(u.id).speed;
                } else if (b.hg_walk_engine_unit(u)) {
                    // cu8g t01 [port]: the Walk "moving" test is untraced (§3.3 [M]); an order in progress or speed, as kUnitMoving.
                    const mv::UnitView v = b.movement_->view(u.id);
                    in[i].kind = 2;
                    in[i].flag = v.has_goal || v.speed > 0.0f;
                }
            }
        };
        if (b.services_.tick.pf && n >= b.services_.parallel_min) (*b.services_.tick.pf)(n, TacticalBattle::kSvcParallelGrain, fill);
        else fill(0, n);
    }
    int model_bone(const objects::ObjectStore& st, objects::ObjectHandle h, std::string_view bone) const override {
        Vec3 unused{};
        return b_->model_bone_point(st, h, bone, unused);
    }
    bool holster_engaged(objects::ObjectId id) const override {
        const TacticalBattle& b = *b_;
        return (b.combat_ && b.combat_->has_unit(id) && b.combat_->current_target(id) != tc::kNoObject) ||
               (b.abilities_ && b.abilities_->is_active(id, ta::kBerserker)) || b.anim_engaged_clip(id) ||
               (b.combat_ && b.combat_->has_unit(id) && (b.combat_->flags(id) & tc::kUnitHeroClash) != 0);
    }
    bool in_combat(objects::ObjectId id) const override { return b_->combat_ && b_->combat_->has_unit(id); }
    void play_clip(objects::ObjectId id, int32_t anim, bool loop, float speed, float blend) override {
        b_->play_battle_clip(id, anim, loop, speed, blend);
    }
    uint32_t launch_saber(const BattleHangarState::SaberThrow& s) override {
        tc::SaberLaunch l;
        l.thrower = s.thrower;
        l.owner = b_->combat_->owner(s.thrower);
        l.projectile = s.projectile >= 0 ? static_cast<uint32_t>(s.projectile) : 0xFFFFFFFFu;
        l.from = b_->combat_->target_point(s.thrower);
        l.fire_at = tactical::Vec3{s.aim.x, s.aim.y, s.aim.z};
        l.target = s.target;
        return b_->combat_->launch_saber(l, b_->frame_);
    }
    bool saber_position(uint32_t serial, Vec3& out) const override {
        tactical::Vec3 sp;
        if (!b_->combat_->saber_position(serial, sp)) return false;
        out = Vec3{sp.x, sp.y, sp.z};
        return true;
    }
    Vec3 combat_position(objects::ObjectId id) const override {
        const tactical::Vec3 p = b_->combat_->position(id);
        return Vec3{p.x, p.y, p.z};
    }

private:
    TacticalBattle* b_;
    TacticalMode* mode_;
};

bool TacticalBattle::hg_is_spawner(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    return spawn_squadron_behavior() != objects::kNoBehavior && type < types.size() &&
           types.has_behavior(static_cast<objects::TypeIndex>(type), objects::BehaviorSet::Union, spawn_squadron_behavior());
}

void TacticalBattle::hg_use_type(std::vector<uint32_t>& used, objects::TypeIndex t) const {
    if (t == objects::kNone || t >= catalog_->types().size()) return;
    const auto ut = static_cast<uint32_t>(t);
    if (std::find(used.begin(), used.end(), ut) == used.end()) used.push_back(ut);
}

// A launchable / buildable type with its Squadron_Units / Company_Units members and team types.
void TacticalBattle::hg_use_spawnable(std::vector<uint32_t>& used, objects::TypeIndex t) const {
    if (t == objects::kNone) return;
    const auto x = static_cast<int32_t>(t);
    hg_use_type(used, t);
    const auto use_members = [&](const std::vector<int32_t>& members) {
        for (const int32_t m : members) hg_use_type(used, static_cast<objects::TypeIndex>(m));
        uint32_t ot = 0xFFFFFFFFu, bt = 0xFFFFFFFFu, squad = 0;
        if (bt_team(static_cast<uint32_t>(x), static_cast<uint32_t>(members.front()), ot, bt, squad)) {
            hg_use_type(used, static_cast<objects::TypeIndex>(ot));
            hg_use_type(used, static_cast<objects::TypeIndex>(bt));
        }
    };
    std::vector<int32_t> members, squadron;
    if (oi_company_members(x, members) && !members.empty()) use_members(members);
    // #327 t05: a space hangar launches a type with Squadron_Units as that squadron, Company_Units or not.
    if (space_ && BattleHangarWorks::squadron_members(catalog_->types(), x, squadron) && squadron != members) use_members(squadron);
}

// What `type` can bring into the battle: its tactical production list (every faction row; _Multiplayer in a skirmish,
// _Campaign otherwise, #660), its spawn lists (every tech slot) and the next level of a station.
void TacticalBattle::hg_use_reachable(std::vector<uint32_t>& used, uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    const auto ti = static_cast<objects::TypeIndex>(type);
    for (const std::string_view tok : types.get(ti, buildable_list_tag())) hg_use_spawnable(used, types.resolve_name(hg_trim(tok)));
    if (hg_is_spawner(type))
        for (const auto* slots : {kStartingTech, kReserveTech})
            for (uint32_t k = 0; k < th::kTechSlots; ++k) {
                const th::SpawnList list = th::parse_spawn_list(types.get(ti, *slots[k]), [&types](std::string_view n) {
                    const objects::TypeIndex x = types.resolve_name(n);
                    return x == objects::kNone ? -1 : static_cast<int32_t>(x);
                });
                for (const th::SpawnEntry& e : list)
                    if (e.type >= 0) hg_use_spawnable(used, static_cast<objects::TypeIndex>(e.type));
            }
    const std::string_view next = hg_trim(types.get(ti, objects::tags::Next_Level_Base));
    if (!next.empty()) hg_use_type(used, types.resolve_name(next));
}

void TacticalBattle::hg_add_script_types(size_t first) {
    std::vector<uint32_t>& used = tables_state_.types_used;
    // Until neither step adds a type, so a load, which adds the saved types at once, ends with the same list and hangar
    // indices.
    for (size_t i = first, before = 0; before != used.size();) {
        before = used.size();
        oi_add_ability_types();
        const size_t extended = used.size();
        for (; i < used.size(); ++i) hg_use_reachable(used, used[i]);
        if (used.size() != extended) tables_extend();
    }
    if (hangars_)
        for (th::HangarDesc& d : hg_describe(first)) hangars_->add_desc(std::move(d));
}

void TacticalBattle::hg_add_types() {
    // The types a spawner can launch (every tech slot), their Squadron_Units / Company_Units members and team types, and
    // the station chain (Next_Level_Base) join the battle tables before combat exists. Transitive, at most three rebuilds.
    if (!tables_state_.data) return;
    // One pass over `used` (snapshot at its start), appending what it reaches. Reads only the const type data.
    const auto grow = [&](std::vector<uint32_t>& used) {
        const std::vector<uint32_t> now = used;
        for (const uint32_t t : now) hg_use_reachable(used, t);
    };
    // #109: the passes below find a station chain one level per pass (Next_Level_Base), and each extend would load only
    // that level's models. The same passes on a copy give every type they will add, whose models load in one parallel
    // batch first (cache only: the extends find them loaded; same tables).
    if (tables_state_.build) {
        std::vector<uint32_t> ahead = tables_state_.types_used;
        const size_t first = ahead.size();
        for (int pass = 0; pass < 3; ++pass) {
            const size_t before = ahead.size();
            grow(ahead);
            if (ahead.size() == before) break;
        }
        if (ahead.size() > first) catalog_->preload_extend(*tables_state_.build, std::span<const uint32_t>(ahead).subspan(first));
    }
    for (int pass = 0; pass < 3; ++pass) {
        const size_t before = tables_state_.types_used.size();
        grow(tables_state_.types_used);
        if (tables_state_.types_used.size() == before) break;
        tables_extend();
    }
}

std::vector<th::HangarDesc> TacticalBattle::hg_describe(size_t first) {
    const objects::GameObjectTypes& types = catalog_->types();
    std::vector<th::HangarDesc> descs;
    const size_t have = hangar_runtime_.hg_land_bones.size();
    auto resolve = [&types](std::string_view n) {
        const objects::TypeIndex x = types.resolve_name(n);
        return x == objects::kNone ? -1 : static_cast<int32_t>(x);
    };
    for (size_t i = first; i < tables_state_.types_used.size(); ++i) {
        const uint32_t t = tables_state_.types_used[i];
        if (!hg_is_spawner(t) || hangar_runtime_.hangar_desc[t] >= 0) continue;
        const auto ti = static_cast<objects::TypeIndex>(t);
        th::HangarDesc d;
        if (t < galaxy_->rules().types.size()) d.name = galaxy_->rules().types[t].name;
        for (uint32_t k = 0; k < th::kTechSlots; ++k) {
            d.starting[k] = th::parse_spawn_list(types.get(ti, *kStartingTech[k]), resolve);
            d.reserve[k] = th::parse_spawn_list(types.get(ti, *kReserveTech[k]), resolve);
        }
        // The schema types it as an int; the value as written (default "5.0") is read as a float.
        const std::string delay(hg_trim(types.get(ti, objects::tags::Spawned_Squadron_Delay_Seconds)));
        if (!delay.empty()) d.delay_seconds = std::strtof(delay.c_str(), nullptr);
        d.community_property = types.get(ti, objects::tags::Is_Community_Property);
        d.station = star_base_behavior() != objects::kNoBehavior &&
                    types.has_behavior(ti, objects::BehaviorSet::Union, star_base_behavior());
        // r3g t03 (STATION_HANGARS_SOUND §2.1 / §2.5 land): the spawn bones, their fly-out distances, the distance
        // without one ([port] the type's movement radius; retail: a model size) and Spawn_Garrison_On_Load.
        std::vector<std::string> bones;
        for (const std::string_view b : types.get(ti, objects::tags::Spawned_Squadron_Location_Bones))
            if (!hg_trim(b).empty()) bones.emplace_back(hg_trim(b));
        d.land_bones = static_cast<uint32_t>(bones.size());
        for (const std::string_view f : types.get(ti, objects::tags::Spawned_Squadron_Location_Flyout_Distances)) {
            const std::string v(hg_trim(f));
            if (!v.empty()) d.land_flyouts.push_back(std::strtof(v.c_str(), nullptr));
        }
        d.default_flyout = mv::unit_desc_from_type(types, t).radius;
        d.garrison_on_load = types.get(ti, objects::tags::Spawn_Garrison_On_Load);
        hangar_runtime_.hg_land_bones.push_back(std::move(bones));
        hangar_runtime_.hangar_desc[t] = static_cast<int32_t>(have + descs.size());
        descs.push_back(std::move(d));
    }
    return descs;
}

void TacticalBattle::hg_setup(TacticalMode& mode) {
    hangar_runtime_.hg_mode = &mode;  // the HOLSTER_WEAPON attach of map-load objects runs before l1_setup
    const objects::GameObjectTypes& types = catalog_->types();
    engine_loops_.set_space_idle_movement_speed(catalog_->space_idle_movement_speed());
    hg_.tech_bonus.assign(bt_.player_count(), 0);
    hangar_runtime_.hangar_desc.assign(types.size(), -1);
    std::vector<th::HangarDesc> descs = hg_describe(0);
    th::HangarConfig hc;
    hc.skirmish = cfg_.skirmish;
    hc.land = !space_;  // r3g t03
    hangars_ = std::make_unique<th::HangarSystem>(*combat_, std::move(descs), hc);
    hangars_->set_abilities(abilities_.get());
    th::HangarHost h;
    h.tech_level = [this](int32_t p) { return hangar_rules().tech(p); };
    h.in_hyperspace = [this](tc::ObjectId id) { return l1_.departing(static_cast<objects::ObjectId>(id)); };
    // the skirmish start-force re-delivery list (SKIRMISH_SETUP §2.4; skirmish map battles only).
    if (skirmish_map()) h.pending_delivery = [this](int32_t p, bool pop) { return sk_pending_delivery(p, pop); };
    // the land structure clips (Structure Open / Hold / Close: static clip data from the model, the clip played on
    // the animation world when one is attached; the finish = one_shot_frames) and the spawn bones (bind-pose bone point
    // and the bone's x axis as the spawn facing, #44 t02). #57 t02: each play is index 0xFFFF (0x594880 / 0x593760), the
    // variant drawn (clip_variant: from the service's RNG, else the tick's, else - between ticks, a Lua despawn - the
    // host's synced RNG) and timed on that variant; Hold loops.
    h.clip = [this](tc::ObjectId id, int32_t anim_type, bool loop, SimRng* rng, uint32_t& finish) {
        if (!hangar_runtime_.hg_mode) return false;
        const auto oid = static_cast<objects::ObjectId>(id);
        const uint32_t v = clip_variant(*hangar_runtime_.hg_mode, oid, anim_type, rng ? rng : services_.tick.rng ? services_.tick.rng : bt_.synced_rng());
        uint32_t frames = 0;
        float fps = 0.0f;
        if (!anim_clip_info(*hangar_runtime_.hg_mode, oid, anim_type, frames, fps, v) || !(fps > 0.0f)) return false;
        (void)play_clip(*hangar_runtime_.hg_mode, oid, static_cast<uint8_t>(anim_type), 0.0f, 1.0f, services_.tick.global_frame, loop, v);
        finish = loop ? 0u : clip_finish_frames(frames, fps);
        return true;
    };
    h.land_bone = [this](tc::ObjectId id, uint32_t bone, tactical::Vec3& pos, tactical::Vec3& facing) {
        if (!hangar_runtime_.hg_mode) return false;
        const objects::ObjectStore& st = hangar_runtime_.hg_mode->primary();
        const objects::ObjectHandle oh = st.find(static_cast<objects::ObjectId>(id));
        if (!st.exists(oh) || st.type(oh) >= hangar_runtime_.hangar_desc.size()) return false;
        const int32_t di = hangar_runtime_.hangar_desc[st.type(oh)];
        if (di < 0 || static_cast<size_t>(di) >= hangar_runtime_.hg_land_bones.size() || bone >= hangar_runtime_.hg_land_bones[static_cast<size_t>(di)].size()) return false;
        Vec3 p{};
        const std::string& name = hangar_runtime_.hg_land_bones[static_cast<size_t>(di)][bone];
        if (model_bone_point(st, oh, name, p) <= 0) return false;
        Vec3 f = st.facing(oh);
        // #44 t02 (the launch 0x594dc0 and the bulk spawn 0x593960, read 2026-11-23 [H], recorded on #44; replaces
        // R3G_ANIM_TIMED_RE §3's [port] note): the spawn facing is the bone's world x axis (its matrix column 0 turned into
        // Euler angles), not the structure's facing. Bind pose [M]: retail reads the live model instance, which may be
        // playing Structure Open. A bone axis with no planar part keeps the structure's facing.
        float ax = 0.0f, ay = 0.0f;
        if (catalog_->bone_x_axis(static_cast<uint32_t>(st.type(oh)), space_, true, name, ax, ay)) {
            float fx = f.x, fy = f.y;
            const float len2 = fx * fx + fy * fy;
            if (len2 > 0.0f) {
                const float inv = 1.0f / dmath::sqrt(len2);
                fx *= inv;
                fy *= inv;
            } else {
                fx = 1.0f;
                fy = 0.0f;
            }
            f = Vec3{fx * ax - fy * ay, fy * ax + fx * ay, 0.0f};  // unit-local (x forward, y left) -> world
        }
        pos = tactical::Vec3{p.x, p.y, p.z};
        facing = tactical::Vec3{f.x, f.y, 0.0f};
        return true;
    };
    // trl2 t06 (STATION_HANGARS_SOUND §2.4 items 2 and 7, read 2026-11-20 from 0x593350 / 0x594600):
    // item 2 - a campaign battle at a planet whose corruption is Corruption_Bribery (5): nothing launches unless the
    // battle planet's OWNER's faction has Benefits_From_Corruption (the planet object's +0x58, not the spawner's owner).
    // [port] a planet without an owning player does not block (retail reads through a null faction there).
    // item 7 - a spawn type the battle planet's type restricts (Planet_Restricted_Unit_Categories / _Types, 0x373490).
    // Item 1 (cinematic camera) stays unset: its second condition, controller int +0x380 (0x140b27d90) == 0, never holds
    // in retail (static init -1, End_Cinematic_Mode 0x2cbb80 resets it to -1, no other writer), so the gate is dead.
    // Bay bones: the hangar's own bind-pose frame of the attachment bone (HardpointDesc attach_x), no host hook.
    if (!cfg_.skirmish && req_.info.planet < galaxy_->planets().size() && galaxy_->planets()[req_.info.planet].is_planet) {
        const PlanetIndex bp = req_.info.planet;
        h.corruption_blocked = [this, bp](int32_t) {
            constexpr int8_t kCorruptionBribery = 5;
            const galactic::PlanetState& ps = galaxy_->planets()[bp];
            if (ps.corruption != kCorruptionBribery) return false;
            const int32_t po = ps.owner;
            if (po < 0 || static_cast<size_t>(po) >= galaxy_->players().size()) return false;
            const uint32_t f = galaxy_->players()[static_cast<size_t>(po)].faction;
            return f < galaxy_->rules().factions.size() && !galaxy_->rules().factions[f].benefits_from_corruption;
        };
        h.planet_restricted = [this, bp](int32_t type) {
            return type >= 0 && galaxy_->planet_restricts(bp, static_cast<uint32_t>(type));
        };
    }
    hangars_->set_host(std::move(h));
    contents_ = std::make_unique<th::ContentsSystem>();
    production_ = std::make_unique<th::TacticalProduction>();
}

void TacticalBattle::hg_ability_host(tactical::abilities::AbilityHost& h) {
    h.squadron_deploy_ready = [this](tc::ObjectId carrier) { return hangars_ && hangars_->deploy_ready(carrier); };
    h.squadron_deploy = [this](tc::ObjectId carrier, uint32_t frame, float recharge) {
        if (hangars_) hangars_->deploy_squad(carrier, frame, recharge);
    };
    h.upgrade_container = [this](tc::ObjectId upgrade) { return contents_ ? contents_->container_of(upgrade) : tc::kNoObject; };
}

bool TacticalBattle::hg_engine_unit(const Unit& u) const {
    // SimpleSpace locomotor service (§3.3): space, movable, not a fighter / squadron member / hangar launch.
    if (!space_ || !u.movable || !movement_ || !movement_->has_unit(u.id)) return false;
    if (movement_->locomotor_of(u.id) == mv::LocomotorKind::Fighter) return false;
    if ((u.flags_3a2 & 2u) != 0) return false;
    const Participant& p = parts_[u.participant];
    return flies_as_transport(p) || rules_->type(p.type).members.empty();
}

bool TacticalBattle::hg_walk_engine_unit(const Unit& u) const {
    // cu8g t01 (§3.3 last row): the land Walk locomotor (LocomotorKind::Default on land) calls the same switch.
    if (space_ || !u.movable || !movement_ || !movement_->has_unit(u.id)) return false;
    return movement_->locomotor_of(u.id) == mv::LocomotorKind::Default;
}

void TacticalBattle::saber_throw_service(TacticalMode& mode) {
    if (hg_.sabers.empty()) return;
    TacticalBattleHangarHost host(*this, &mode);
    hg_works(host).saber_throw_service(mode.primary());
}

void TacticalBattle::hg_holster_service() {
    if (!hangar_runtime_.hg_mode) return;
    TacticalBattleHangarHost host(*this);
    hg_works(host).holster_service(hangar_runtime_.hg_mode->primary());
}

void TacticalBattle::hg_adopt(const Unit& u, SimRng& rng) {
    TacticalBattleHangarHost host(*this);
    hg_works(host).adopt(hangar_runtime_.hg_mode ? &hangar_runtime_.hg_mode->primary() : nullptr, u.h, u.id, u.type, hg_engine_unit(u) || hg_walk_engine_unit(u), rng);
}

// SP5 (read old, write new, commit in index order): the per-unit inputs (which service, speed / hyperspace or moving) come
// from const reads and are gathered in parallel into per-unit slots; EngineLoops (sorted records, an op list) is then
// serviced serially in unit order, as before.
void TacticalBattle::hg_engine_service() {
    TacticalBattleHangarHost host(*this);
    hg_works(host).engine_service();
}

objects::ObjectId TacticalBattle::hg_spawn_squadron(TacticalMode& mode, int32_t type, std::span<const int32_t> members, int32_t owner,
                                                   Vec3 origin, Vec3 facing, bool launched, SimRng& rng, std::vector<objects::ObjectId>& ordered) {
    objects::ObjectStore& store = mode.primary();
    objects::ObjectId bound = objects::kNoObjectId;
    // Squadron: the members at the bay origin with its facing (ids ascending), then the team container.
    std::vector<objects::ObjectHandle> hs;
    for (const int32_t m : members) {
        objects::SpawnParams sp;
        sp.type = static_cast<objects::TypeIndex>(m);
        sp.owner = owner;
        sp.position = origin;
        sp.facing = facing;
        const objects::ObjectHandle h = mode.spawn(sp, 1.0f);
        if (h) hs.push_back(h);
    }
    if (hs.empty()) return objects::kNoObjectId;
    uint32_t team_obj = 0xFFFFFFFFu, team_beh = 0xFFFFFFFFu, squad = 0;
    uint32_t ci = 0xFFFFFFFFu;
    if (bt_team(static_cast<uint32_t>(type), static_cast<uint32_t>(store.type(hs.front())), team_obj, team_beh, squad)) {
        objects::SpawnParams sp;
        sp.type = static_cast<objects::TypeIndex>(team_obj);
        sp.owner = owner;
        sp.position = origin;
        sp.facing = facing;
        const objects::ObjectHandle ch = store.create(sp);
        if (store.alive(ch)) {
            Container ct;
            ct.id = store.id(ch);
            ct.h = ch;
            ct.team = true;
            ct.type = team_beh;
            ct.owner = owner;
            ct.squad_type = static_cast<uint32_t>(type);  // S7 fighters: Squadron_Formation_Error_Tolerance
            ci = static_cast<uint32_t>(teams_.containers.size());
            teams_.add_container(ct);
            ++stats_.containers;
        }
    }
    std::vector<tc::ObjectId> group;
    for (const objects::ObjectHandle h : hs) {
        const objects::ObjectId id = store.id(h);
        if (bt_adopt_built(mode, h, owner, 1.0f, &rng, false, ci) == 0xFFFFFFFFu) {
            store.destroy(h);
            continue;
        }
        if (Unit* u = unit_by_id(id)) {
            // q6 land end chain: a company without a team type (e.g. Boba_Fett_Team_Land_MP, one hero) has no
            // container, so bt_adopt_built left its members immobile (only map / team members move there). They move
            // like oi_spawn_unit's single units. Land production no longer comes here (SKIRMISH_SETUP §3.1: it
            // goes to the pool and lands through deploy, which moves such members); [port] kept for hangar launches.
            const objects::TypeIndex mt = store.type(h);
            if (ci == 0xFFFFFFFFu && !u->movable && movement_ && mode.movable(h) &&
                catalog_->types().has_behavior(mt, objects::BehaviorSet::Union, objects::beh::Locomotor)) {
                const auto ut = static_cast<uint32_t>(mt);
                mv::UnitDesc md = mv::unit_desc_from_type(catalog_->types(), ut);
                md.locomotor = mv::locomotor_kind_from_type(catalog_->types(), ut, space_ ? mv::MoveMode::Space : mv::MoveMode::Land);
                const Vec3 p = store.position(h), f = store.facing(h);
                md.id = id;
                md.pos = {p.x, p.y};
                md.z = p.z;
                md.yaw_deg = dmath::atan2(f.y, f.x) * (180.0f / dmath::kPiF);
                md.owner = owner;
                mv_type_extents(md, ut);  // s78n t20
                arrival_note(md.id, ArrivalStep::Movement, md.owner);
                movement_->add_unit(md);
                u->movable = true;
            }
            if (launched) u->flags_3a2 = static_cast<uint8_t>(u->flags_3a2 | 2u);  // hangar spawned (+0x3a2 |= 2)
            if (u->movable) ordered.push_back(id);
        }
        group.push_back(id);
    }
    if (ci != 0xFFFFFFFFu) {
        if (group.empty()) {
            teams_.containers[ci].removed = true;
            store.destroy(teams_.containers[ci].h);
        } else {
            abilities_->add_container(teams_.containers[ci].id, desc_of(team_beh), owner, group, frame_, &rng);
            // cu8j t02 (MOVEMENT §4.7.3): SpawnSquadron 0x593960 runs the team helper 0x2a5a60, which adopts the
            // container (0x39bcb0, return 0x2a61d5): one ctor draw when it qualifies (space: a fighter member).
            (void)mv_adopt(mode, teams_.containers[ci].h, rng);
            bound = teams_.containers[ci].id;
        }
    } else if (!group.empty()) {
        bound = group.front();  // [port] no team type: the first member stands for the squadron
    }
    return bound;
}

void TacticalBattle::hg_tick(TacticalMode& mode, SimRng& rng) {
    if (!hangars_) return;
    TacticalBattleHangarHost host(*this, &mode);
    hg_works(host).launches(mode.primary(), rng);
}

bool TacticalBattle::hg_move_done(objects::ObjectId id) const {
    // [port] signal 10 = the object's move finished: no goal left on the mover, or on every live member of a container.
    if (!movement_) return true;
    if (movement_->has_unit(id)) {
        const mv::UnitView v = movement_->view(id);
        return !v.has_goal && !v.pushed;
    }
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || u.container >= teams_.containers.size() || teams_.containers[u.container].id != id) continue;
        if (!movement_->has_unit(u.id)) continue;
        const mv::UnitView v = movement_->view(u.id);
        if (v.has_goal || v.pushed) return false;
    }
    return true;
}

// ---- station contents / skirmish tactical production (contents.hpp HOST WIRING) ----

std::vector<TacticalBattle::BuildOptionInfo> TacticalBattle::station_build_options(const objects::ObjectStore& st, int32_t player,
                                                                                   objects::ObjectId builder) const {
    std::vector<BuildOptionInfo> out;
    if (!production_enabled() || player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return out;
    const objects::ObjectHandle bh = st.find(builder);
    if (!st.alive(bh) || st.owner(bh) != player) return out;
    const objects::GameObjectTypes& types = catalog_->types();
    std::string faction;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(player)].faction;
    if (f < galaxy_->rules().factions.size()) faction = galaxy_->rules().factions[f].name;
    const float credits = callbacks_.credits_get ? callbacks_.credits_get(player) : 0.0f;
    bool in_row = false;
    for (const std::string_view tok : types.get(st.type(bh), buildable_list_tag())) {
        const objects::TypeIndex t = types.resolve_name(hg_trim(tok));
        if (t == objects::kNone) {
            in_row = hg_same(tok, faction);
            continue;
        }
        if (!in_row) continue;
        BuildOptionInfo o;
        o.type = static_cast<int32_t>(t);
        o.cost = tactical_price(t);  // #660: 0x496d80's base price 0x3743f0 (campaign: _Campaign, else _Multiplayer)
        for (const th::BuildOrder& q : production_->queue(player))
            if (q.builder == builder && q.type == o.type) ++o.queued;
        const uint8_t c = hangar_rules().build_check(st, player, builder, t);
        if (c == 1) continue;  // not buildable here (e.g. outside the battle tables)
        // #697 (0x288b80 [H]): a missing prerequisite, a limit the live or lifetime count reaches, or a later upgrade level
        // owned leaves the type off the bar; only a limit reached through the queued orders shows it disabled.
        if (!hangar_rules().bar_listed(st, player, t)) continue;
        o.block = c != 0 ? c : (static_cast<float>(o.cost) > credits ? uint8_t{3} : uint8_t{0});
        if (o.block == 0 && hangar_rules().queue_full(player, t)) o.block = 1;  // QueueFull (build bar item 4)
        out.push_back(o);
    }
    return out;
}

void TacticalBattle::track_upgrade(bool add, objects::ObjectHandle h, const objects::ObjectStore& store) {
    // #459: campaign battles only (the persistence gate of the pads, 0x42f160).
    if (!callbacks_.upgrade_track || cfg_.skirmish || req_.sandbox || !store.exists(h)) return;
    callbacks_.upgrade_track(add, store.owner(h), static_cast<uint32_t>(store.type(h)));
}

void TacticalBattle::set_garrison_spawn(objects::ObjectId id, bool on) {
    if (!hangars_ || !hangars_->has_carrier(id)) return;
    hangars_->set_spawn_enabled(id, on);
    hg_.used = true;
}

void TacticalBattle::hg_make_host() { hg_host_ = std::make_unique<TacticalBattleHangarHost>(*this); }

void TacticalBattle::hg_production_done(int32_t player, uint32_t type, bool to_pool) {
    ProductionDone d;
    d.player = player;
    d.type = type;
    if (to_pool) (void)add_built_reserve(player, d.type, d.key);
    records_.production_done_.push_back(d);
}

BattleHangarWorks TacticalBattle::hg_works(BattleHangarWriteHost& host) {
    return BattleHangarWorks(host, hg_, BattleHangarSystems{contents_.get(), production_.get(), hangars_.get(), &engine_loops_, &hangar_runtime_.hangar_desc,
                                                            &hangar_runtime_.hg_holster_types});
}

// #882: the glue that writes battle state is BattleHangarWorks (battle_hangar_works.cpp); these are its battle entries.
void TacticalBattle::hg_production(TacticalMode& mode, SimRng& rng) {
    TacticalBattleHangarHost host(*this, &mode);
    hg_works(host).production(mode.primary(), rng);
}

commands::RejectReason TacticalBattle::hg_production_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev, bool ai) {
    if (!production_enabled()) return commands::RejectReason::Unhandled;
    BattleHangarWorks::ProductionOrder o;
    o.location = ev.u("location");
    if (o.location == commands::kNoObject || o.location > 0x7FFFFFFFu) return commands::RejectReason::InvalidTarget;
    o.cancel = ev.u("cancel") != 0;
    if (o.cancel) o.index = ev.u("index");
    else o.type = ev.u("type_index");
    TacticalBattleHangarHost host(*this, &mode);
    return hg_works(host).production_command(mode.primary(), static_cast<int32_t>(player), o, ai);
}

void TacticalBattle::hg_station_upgrade(TacticalMode& mode, const tactical::abilities::SpawnRequest& q) {
    TacticalBattleHangarHost host(*this, &mode);
    hg_works(host).station_upgrade(mode.primary(), q.source, q.target);
}

void TacticalBattle::hg_unit_removed(objects::ObjectId id) {
    TacticalBattleHangarHost host(*this);
    hg_works(host).unit_removed(id);
}

void TacticalBattle::hg_remove_silently(objects::ObjectId id, const objects::ObjectStore& store) {
    TacticalBattleHangarHost host(*this);
    hg_works(host).remove_silently(id, store);
}

void TacticalBattle::hg_publish_engine_requests() {
    records_.engine_loop_requests_.assign(engine_loops_.requests().begin(), engine_loops_.requests().end());
    engine_loops_.clear_requests();
}

void TacticalBattle::hg_hash(StateHasher& h) const {
    if (hangars_) hangars_->hash(h);
    h.u32(hg_.launches);
    h.u32(static_cast<uint32_t>(hg_.tech_bonus.size()));
    for (const int32_t t : hg_.tech_bonus) h.i32(t);
    if (!hg_.prod_used) return;  // station contents / tactical production (absent until used)
    if (contents_) contents_->hash(h);
    if (production_) production_->hash(h);
    h.u32(static_cast<uint32_t>(hg_.order_cost.size()));
    for (const BattleHangarState::OrderCost& c : hg_.order_cost) {
        h.u32(c.order);
        h.i32(c.player);
        h.f32(c.cost);
        h.boolean(c.ai);
    }
    h.u32(static_cast<uint32_t>(hg_.upgrade_objs.size()));
    for (const BattleHangarState::UpgradeObject& u : hg_.upgrade_objs) h.i32(u.id);
}

}  // namespace alamo::sim

namespace alamo::sim {

// ---- planet-bonus upgrade objects (legacy docs/re/GALAB_ABILITIES_RE.md §4.3) ----------------------------------------

void TacticalBattle::ga_add_types() {
    if (cfg_.skirmish) {  // no galactic planets behind a skirmish
        production_state_.ga_upgrades.clear();
        production_state_.corruption_upgrades.clear();
    }
    if (!tables_state_.data || (production_state_.ga_upgrades.empty() && production_state_.corruption_upgrades.empty())) return;
    const size_t before = tables_state_.types_used.size();
    for (const auto* list : {&production_state_.ga_upgrades, &production_state_.corruption_upgrades})
        for (const auto& [player, t] : *list) {
            (void)player;
            if (std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), t) == tables_state_.types_used.end()) tables_state_.types_used.push_back(t);
        }
    if (tables_state_.types_used.size() != before) tables_extend();
}

void TacticalBattle::ga_spawn_upgrades(TacticalMode& mode) {
    // 0x2afc10 per battle player [H]: each listed type that has no Previous_Upgrade_Level_Type (type +0xa60) and is not
    // yet owned by the player at that level or a later one (the Next_Upgrade_Level_Type chain, type +0xa70) is created
    // for the player at the origin (0x29f810). The affiliation test (0x3751a0) was applied when the list was made.
    // [port] The object joins the ability system like a produced DUMMY_UPGRADE (add_container), so its automatic
    // abilities apply; it is tracked with the production upgrades (hashed and saved with them).
    // #68: then the per-planet corruption upgrades (set_corruption_upgrades), with no level or ownership test.
    if (!production_state_.ga_spawn || !abilities_) {  // a battle rebuilt by a save load (its objects come from the save), or no abilities
        production_state_.ga_upgrades.clear();
        production_state_.corruption_upgrades.clear();
        return;
    }
    const objects::GameObjectTypes& types = catalog_->types();
    objects::ObjectStore& store = mode.primary();
    const auto owns_level = [&](int32_t player, uint32_t t) {
        for (int guard = 0; guard < 16 && t < types.size(); ++guard) {
            for (const objects::ObjectHandle h : store.all_objects())
                if (store.alive(h) && store.owner(h) == player && static_cast<uint32_t>(store.type(h)) == t) return true;
            const objects::TypeIndex next =
                types.resolve_name(hg_trim(types.get(static_cast<objects::TypeIndex>(t), objects::tags::Next_Upgrade_Level_Type)));
            if (next == objects::kNone) break;
            t = static_cast<uint32_t>(next);
        }
        return false;
    };
    const auto spawn = [&](int32_t player, uint32_t t) {  // 0x29f810 at the origin
        objects::SpawnParams sp;
        sp.type = static_cast<objects::TypeIndex>(t);
        sp.owner = player;
        sp.position = Vec3{};
        sp.facing = Vec3{1.0f, 0.0f, 0.0f};
        const objects::ObjectHandle h = store.create(sp);
        if (!store.alive(h)) return;
        const objects::ObjectId id = store.id(h);
        const std::vector<tc::ObjectId> none;
        abilities_->add_container(id, desc_of(t), player, none, frame_, bt_.synced_rng());
        hg_.upgrade_objs.push_back(BattleHangarState::UpgradeObject{id, h});
        hg_.prod_used = true;
    };
    for (const auto& [player, t] : production_state_.ga_upgrades) {
        if (t >= types.size()) continue;
        const auto ti = static_cast<objects::TypeIndex>(t);
        if (!hg_trim(types.get(ti, objects::tags::Previous_Upgrade_Level_Type)).empty()) continue;
        if (owns_level(player, t)) continue;
        spawn(player, t);
    }
    for (const auto& [player, t] : production_state_.corruption_upgrades)
        if (t < types.size()) spawn(player, t);
    production_state_.ga_upgrades.clear();
    production_state_.corruption_upgrades.clear();
}

// #478: the skirmish_upgrade sidebar's inputs (see the header). Presentation only: nothing here is written.
void TacticalBattle::sidebar_feed(int32_t player, SidebarFeed& out) const {
    out = {};
    if (!l1_.battle_mode() || !catalog_ || !galaxy_) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::ObjectStore& st = l1_.battle_mode()->primary();
    const auto mine = [&](int32_t owner) { return owner >= 0 && bt_relation(owner, player) == 0; };
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.alive(h) || !mine(st.owner(h)) || !st.has_behavior(h, objects::beh::DummyUpgrade)) continue;
        const objects::TypeIndex t = st.type(h);
        if (t < types.size() && types.get_bool(t, objects::tags::Show_In_Sidebar_When_Complete)) out.completed.push_back(t);
    }
    if (production_) {
        const auto& ps = galaxy_->players();
        for (size_t p = 0; p < ps.size(); ++p) {
            if (!mine(static_cast<int32_t>(p))) continue;
            bool seen[2] = {false, false};
            for (const tactical::hangar::BuildOrder& o : production_->queue(static_cast<int32_t>(p))) {
                if (o.queue > 1 || seen[o.queue]) continue;
                seen[o.queue] = true;  // the queue's head only (0x497580(q, 0))
                if (o.type < 0 || static_cast<size_t>(o.type) >= types.size()) continue;
                const auto t = static_cast<objects::TypeIndex>(o.type);
                if (types.has_behavior(t, objects::BehaviorSet::Generic, objects::beh::DummyUpgrade) &&
                    types.get_bool(t, objects::tags::Show_In_Sidebar_While_Building))
                    out.building.emplace_back(t, o.built_fraction());
            }
        }
    }
    if (!space_) {
        const tactical::combat::WeatherSystem& w = weather_.current();
        const tactical::combat::WeatherData* d = w.data();
        // 0x468860: the current type's record above intensity 0.5, else the first (clear) record. [port] Only while the
        // weather runs.
        if (w.active() && d)
            out.weather_icon = d->modifiers[w.intensity() > 0.5f ? static_cast<size_t>(w.type()) : size_t{0}].icon;
    } else if (!cfg_.skirmish) {
        out.interdicted = retreat_refusal(player) == 3;
    }
}

std::string TacticalBattle::weather_objective_text() const {
    const tactical::combat::WeatherData* d = weather_.current().data();
    if (space_ || !d) return {};
    const bool over = weather_.current().active() && weather_.current().intensity() > 0.5f;
    return d->modifiers[over ? static_cast<size_t>(weather_.current().type()) : size_t{0}].objective_text;
}

}  // namespace alamo::sim
