#include "battle_ai_impl.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/sim/reinforcement.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/movement/land_path.hpp"    // line_passable (attack position terrain check)
#include "alamo/tactical/movement/unit_params.hpp"

namespace alamo::sim {

using battle_ai_detail::combat_hard_points;
using battle_ai_detail::kBuildObjects;
using battle_ai_detail::kUnitAi;

// the TacticalAiHost answers of this AI slot (critical lane; the overrides read the battle while `valid` is false).
void BattleAi::capture_lane_view() {
    ALAMO_PROFILE_SCOPE("tac.ai.capture");  // wall clock only
    profile::Steps steps;
    view_.valid = false;
    ensure_type_facts();
    const auto players = static_cast<int32_t>(host_->players());
    const auto np = static_cast<size_t>(players);
    view_.players = players;
    view_.enemy.assign(np * np, 0);
    // Pads (build_pads / build_pad_check run on the AI lane from these and the snapshot store): pad states, relations of
    // the galactic players, their factions, the live battle units.
    view_.frame = b_->frame();
    capture_pads();
    const auto& gps = b_->galaxy()->players();
    view_.allied_n = static_cast<int32_t>(gps.size());
    view_.allied.assign(gps.size() * gps.size(), 0);
    view_.faction.assign(gps.size(), std::string());
    for (int32_t p = 0; p < view_.allied_n; ++p) {
        for (int32_t q = 0; q < view_.allied_n; ++q)
            view_.allied[static_cast<size_t>(p * view_.allied_n + q)] = b_->bt_allied(p, q) ? 1 : 0;
        if (gps[static_cast<size_t>(p)].faction < b_->galaxy()->rules().factions.size())
            view_.faction[static_cast<size_t>(p)] = b_->galaxy()->rules().factions[gps[static_cast<size_t>(p)].faction].name;
    }
    view_.live_units.clear();
    for (const TacticalBattle::Unit& u : b_->units())
        if (u.alive && !u.retreated) view_.live_units.push_back(u.id);
    std::sort(view_.live_units.begin(), view_.live_units.end());
    ALAMO_PROFILE_STEP(steps, "tac.cap.pads_scan");
    // the per-player fact tables, from their rules (every host player)
    {
        std::vector<int32_t> all(np);
        for (int32_t p = 0; p < players; ++p) all[static_cast<size_t>(p)] = p;
        facts_.pool.capture(all);
        facts_.reinforce_ok.capture(all);
        facts_.pop_cap.capture(all);
        facts_.pop_used.capture(all);
        facts_.drop_frame.capture(all);
    }
    for (int32_t p = 0; p < players; ++p) {
        const auto pi = static_cast<size_t>(p);
        for (int32_t q = 0; q < players; ++q) view_.enemy[pi * np + static_cast<size_t>(q)] = b_->combat_system()->is_enemy(p, q) ? 1 : 0;
    }
    ALAMO_PROFILE_STEP(steps, "tac.cap.players");
    {  // movement locks: the live battle units and containers (an object not listed reads unlocked)
        std::vector<int32_t> ids;
        for (const TacticalBattle::Unit& u : b_->units())
            if (u.alive && !u.retreated) ids.push_back(u.id);
        for (const TacticalBattle::Container& c : b_->containers())
            if (!c.removed) ids.push_back(c.id);
        facts_.locked.capture(std::move(ids));
    }
    ALAMO_PROFILE_STEP(steps, "tac.cap.locked");
    {  // timed landings still unloading (owner, key); the AI lane waits for every drop's record anyway
        std::vector<std::pair<int32_t, int32_t>> keys;
        for (const TacticalBattle::Landing& l : b_->landings()) {
            const TacticalBattle::Participant& p = b_->participants()[l.participant];
            if (l.timed && l.state != 3) keys.emplace_back(p.owner, static_cast<int32_t>(p.galactic_id));
        }
        facts_.in_flight.capture(std::move(keys));
    }
    // Weather sight factors by Weather_Category (the categories of the types, resolved once).
    resolve_weather_categories();
    view_.weather_sight.assign(weather_categories_.size(), 1.0f);
    if (!b_->is_space())
        for (size_t c = 0; c < weather_categories_.size(); ++c) view_.weather_sight[c] = b_->weather().sight_modifier(weather_categories_[c]);
    ALAMO_PROFILE_STEP(steps, "tac.cap.weather");
    view_.damage = b_->damage_tracking();
    facts_.damage_copy = &view_.damage;  // ref5 t07
    ALAMO_PROFILE_STEP(steps, "tac.cap.damage");
    {
        const objects::ObjectStore& st = mode_->primary();
        view_.units.resize(b_->units().size());
        const TacticalBattle* bt = b_;
        // slice 4f: per unit in parallel (const reads, per-index outputs)
        host_->parallel_for()(static_cast<uint32_t>(b_->units().size()), 32, [&](uint32_t begin, uint32_t end) {
            for (uint32_t i = begin; i < end; ++i) {
                const TacticalBattle::Unit& u = bt->units()[i];
                LaneView::Unit& v = view_.units[i];
                v = {};
                v.id = u.id;
                v.owner = st.owner(u.h);
                v.container = u.container;
                v.live = static_cast<uint8_t>(u.alive && !u.retreated ? 1 : 0);
                v.movable = static_cast<uint8_t>(u.movable ? 1 : 0);
                if (bt->movement_system() && bt->movement_system()->has_unit(u.id)) {  // slice 4e
                    const mv::UnitView m = bt->movement_system()->view(u.id);
                    v.mv = 1;
                    v.has_goal = m.has_goal ? 1 : 0;
                    v.arrived = m.arrived ? 1 : 0;
                    v.gx = m.order_goal.x;
                    v.gy = m.order_goal.y;
                    if (!bt->is_space()) v.mask = bt->movement_system()->mask_of(u.id);  // the attack-position line test
                }
            }
        });
        view_.teams.resize(b_->containers().size());
        for (size_t i = 0; i < b_->containers().size(); ++i) {
            const TacticalBattle::Container& c = b_->containers()[i];
            const bool moving = bt->movement_system() && bt->movement_system()->has_unit(c.id) && bt->movement_system()->view(c.id).has_goal;
            view_.teams[i] = {c.id, static_cast<uint8_t>(c.removed ? 1 : 0), static_cast<uint8_t>(c.team && !c.removed && c.alive > 0 ? 1 : 0),
                              static_cast<uint8_t>(moving ? 1 : 0),
                              c.team && c.type != 0xFFFFFFFFu ? static_cast<objects::TypeIndex>(c.type) : objects::kNone,
                              c.team && c.squad_type != 0xFFFFFFFFu ? static_cast<objects::TypeIndex>(c.squad_type) : objects::kNone};
        }
        for (const LaneView::Unit& u : view_.units)  // a container that is no mover itself moves with its live members
            if (u.live && u.has_goal && u.container < view_.teams.size() && !bt->movement_system()->has_unit(view_.teams[u.container].id))
                view_.teams[u.container].moving = 1;
        view_.finished = b_->finished();  // #634
        view_.drop_facing.resize(np + 1);
        for (size_t p = 0; p <= np; ++p) view_.drop_facing[p] = b_->player_drop_facing(p < np ? static_cast<int32_t>(p) : -1);
        if (view_.map_hints.size() != b_->map_hints().size()) view_.map_hints = b_->map_hints();  // the list only grows
        if (const ShipNames* sn = host_->ship_names(); sn && view_.ship_names.size() != sn->names().size())
            view_.ship_names = sn->names();  // likewise
        view_.retreat_ok.assign(np, 0);
        for (int32_t p = 0; p < players; ++p) view_.retreat_ok[static_cast<size_t>(p)] = b_->retreat_block(p) == 0 ? 1 : 0;
        view_.production = b_->production_enabled();
    }
    if (world_->ai_lane()) capture_l1();  // slice 4e (part 2)
    ALAMO_PROFILE_STEP(steps, "tac.cap.units");
    capture_lane_abilities();
    ALAMO_PROFILE_STEP(steps, "tac.cap.abilities");
    capture_lane_rest();
    ALAMO_PROFILE_STEP(steps, "tac.cap.rest");
    capture_script_reads();  // #816
    ALAMO_PROFILE_STEP(steps, "tac.cap.script_reads");
    view_.valid = true;
    facts_.captured();  // ref5 t07
}

// sp3 slice 4b: one record per object of the ability system or the combat system (ascending id, merged), the answers of
// the bindings' queries at the ability frame. The bridge reads them from here on.
void BattleAi::capture_lane_abilities() {
    lua::capture_lane_abilities(b_->abilities(), b_->frame(), lane_abilities_, host_->parallel_for());
    lua::ObjectBridge& br = world_->object_bridge();
    br.lane_abilities = &lane_abilities_;
    br.lane_write = [this](const lua::LaneWrite& w) { queue_lane_write(w); };
}

bool BattleAi::view_opposite_sides_of_shield(Vec3 a, Vec3 b, int32_t player, bool friendly) const {
    for (const LaneView::Shield& s : view_.side_shields) {
        // the live test's !is_enemy(player, owner); view_hostile knows players 0..255 (none other is hostile)
        if (player >= 0 && (player >= 256 || !view_hostile(static_cast<uint8_t>(player), s.owner)) != friendly) continue;
        auto inside = [&s](Vec3 p) {
            const float dx = p.x - s.x, dy = p.y - s.y, dz = p.z - s.z;
            return dx * dx + dy * dy + dz * dz < s.r2;
        };
        if (inside(a) != inside(b)) return true;
    }
    return false;
}

// What the store-reading fact rules read: the battle (env.view false), or the lane view (the snapshot store, the captured
// pad states, relations, live units and station upgrades) on the AI lane.
struct BattleAi::FactEnv {
    const BattleAi& ai;
    const objects::ObjectStore& st;
    bool view;
    bool allied(int32_t p, int32_t q) const {
        if (!view) return ai.b_->bt_allied(p, q);
        const int32_t n = ai.view_.allied_n;  // as TacticalBattle::bt_relation: unknown players are only allied with themselves
        if (p < 0 || q < 0 || p >= n || q >= n) return p == q;
        return ai.view_.allied[static_cast<size_t>(p * n + q)] != 0;
    }
    bool enemy(int32_t a, int32_t b) const {  // CombatSystem::is_enemy
        if (!view) return ai.b_->combat_system()->is_enemy(a, b);
        const int32_t n = ai.view_.players;
        return a >= 0 && b >= 0 && a < n && b < n && ai.view_.enemy[static_cast<size_t>(a * n + b)] != 0;
    }
    const LaneView::Pad* view_pad(objects::ObjectId pad) const {
        const auto& v = ai.view_.pads;
        const auto it = std::lower_bound(v.begin(), v.end(), pad, [](const LaneView::Pad& p, objects::ObjectId id) { return p.pad < id; });
        return it != v.end() && it->pad == pad ? &*it : nullptr;
    }
    objects::ObjectId pad_contents(objects::ObjectId pad) const {  // TacticalBattle::pad_contents
        if (!view) return ai.b_->pad_contents(pad);
        const LaneView::Pad* p = view_pad(pad);
        return p ? p->contents : objects::kNoObjectId;
    }
    bool in_cooldown(objects::ObjectId pad) const {  // the pad's rebuild cooldown runs past the battle frame
        if (!view) {
            const TacticalBattle::PadState* s = ai.b_->pad_state(pad);
            return s && s->cooldown_end > ai.b_->frame();
        }
        const LaneView::Pad* p = view_pad(pad);
        return p && p->cooldown_end > ai.view_.frame;
    }
    bool rule_blocker(objects::ObjectHandle h, int32_t pad_owner) const {
        if (!view) return ai.b_->pad_rule_blocker(st, h, pad_owner);
        // as TacticalBattle::pad_rule_blocker (tactical_battle_pads.cpp), on the lane view
        static const objects::BehaviorTypeId kBaseShield = objects::behavior_type_id("BASE_SHIELD");
        static const objects::BehaviorTypeId kGroundStructure = objects::behavior_type_id("DUMMY_GROUND_STRUCTURE");
        if (!std::binary_search(ai.view_.live_units.begin(), ai.view_.live_units.end(), st.id(h))) return false;
        if (kBaseShield != objects::kNoBehavior && st.has_behavior(h, kBaseShield)) return false;
        if (kGroundStructure != objects::kNoBehavior && st.has_behavior(h, kGroundStructure)) return false;
        return !allied(pad_owner, st.owner(h));
    }
    std::string faction(int32_t player) const {
        if (view) return player >= 0 && static_cast<size_t>(player) < ai.view_.faction.size() ? ai.view_.faction[static_cast<size_t>(player)] : std::string();
        const auto& ps = ai.b_->galaxy()->players();
        if (player >= 0 && static_cast<size_t>(player) < ps.size() && ps[static_cast<size_t>(player)].faction < ai.b_->galaxy()->rules().factions.size())
            return ai.b_->galaxy()->rules().factions[ps[static_cast<size_t>(player)].faction].name;
        return {};
    }
    template <class F>
    void each_upgrade(F&& f) const {  // the station upgrade records (old, new), battle order
        if (view) {
            for (const auto& [from, to] : ai.view_.upgrades) f(from, to);
            return;
        }
        for (const TacticalBattle::StationUpgrade& u : ai.b_->station_upgrades()) f(u.old_station, u.new_station);
    }
};

BattleAi::FactEnv BattleAi::live_env() const { return FactEnv{*this, mode_->primary(), false}; }
BattleAi::FactEnv BattleAi::view_env() const { return FactEnv{*this, world_->view_store(), true}; }

// ---- the AI lane's remaining host answers, from the capture ----------------------------------------------

objects::ObjectId BattleAi::view_garrison_holder(objects::ObjectId member) const {
    const auto it = std::lower_bound(view_.garrisoned.begin(), view_.garrisoned.end(), member,
                                     [](const std::pair<objects::ObjectId, objects::ObjectId>& e, objects::ObjectId k) { return e.first < k; });
    return it != view_.garrisoned.end() && it->first == member ? it->second : objects::kNoObjectId;
}

// ref5 t04 (Get_Bribe_Cost, §2.8): the battle planet of the parent galactic mode, corrupted or not; -1 without one (a
// skirmish). The story VMs' rule (CampaignBattles::story_bridge_begin), on the battle's own request.
int32_t BattleAi::battle_planet_corruption_live() const {
    GalacticMode* gm = host_->galactic_mode();
    const PlanetIndex p = b_->request().info.planet;
    if (!gm || !gm->sim() || p == kInvalidPlanet || p >= gm->sim()->planets().size()) return -1;
    return gm->sim()->corrupted(p) ? 1 : 0;
}

void BattleAi::capture_lane_rest() {
    profile::Steps steps;  // #646: tac.cap.rest by step
    // Base shields: the ones l1_base_shield_covers counts (store order; the test is an any-of).
    view_.shields.clear();
    if (b_->l1_mode() && !b_->is_space()) {
        static const objects::BehaviorTypeId kBaseShield = objects::behavior_type_id("BASE_SHIELD");
        const objects::ObjectStore& st = b_->l1_mode()->primary();
        if (kBaseShield != objects::kNoBehavior)
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.active(h) || !st.has_behavior(h, kBaseShield)) continue;
                if (b_->combat_system()->has_unit(st.id(h)) && !b_->combat_system()->base_shield_active(st.id(h))) continue;
                const float r = b_->catalog()->types().get(st.type(h), objects::tags::Base_Shield_Radius);
                if (!(r > 0.0f)) continue;
                const Vec3 c = st.position(h);
                view_.shields.push_back({c.x, c.y, c.z, r * r, -1});
            }
    }
    // #636: Are_On_Opposite_Sides_Of_Shield's (the same filter as TacticalBattle::opposite_sides_of_shield)
    view_.side_shields.clear();
    if (b_->l1_mode() && !b_->is_space()) {
        static const objects::BehaviorTypeId kBaseShield = objects::behavior_type_id("BASE_SHIELD");
        const objects::ObjectStore& st = b_->l1_mode()->primary();
        if (kBaseShield != objects::kNoBehavior)
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || !st.has_behavior(h, kBaseShield)) continue;
                const float r = b_->catalog()->types().get(st.type(h), objects::tags::Base_Shield_Radius);
                if (!(r > 0.0f)) continue;
                if (b_->combat_system()->has_unit(st.id(h)) && !b_->combat_system()->base_shield_active(st.id(h))) continue;
                const Vec3 c = st.position(h);
                view_.side_shields.push_back({c.x, c.y, c.z, r * r, st.owner(h)});
            }
    }
    ALAMO_PROFILE_STEP(steps, "tac.cap.rest.shields");
    // The land passability grid (copied when it changed since the last capture).
    if (!b_->is_space() && b_->movement_system()) {
        const mv::PassabilityGrid& g = b_->movement_system()->grid();
        if (!view_.grid_valid || view_.grid_version != g.version() || view_.grid_w != g.width() || view_.grid_h != g.height()) {
            const std::span<const uint32_t> eff = g.effective_values();
            view_.grid_eff.assign(eff.begin(), eff.end());
            view_.grid_w = g.width();
            view_.grid_h = g.height();
            view_.grid_version = g.version();
            view_.grid_valid = true;
        }
    } else {
        view_.grid_valid = false;
        view_.grid_eff.clear();
    }
    ALAMO_PROFILE_STEP(steps, "tac.cap.rest.grid");
    // Combat hard points of every combat object (ascending id).
    view_.hp_index.clear();
    view_.hps.clear();
    if (const tc::CombatSystem* cs = b_->combat_system()) {
        const objects::ObjectStore& st = mode_->primary();
        std::vector<objects::ObjectId> ids;
        for (const objects::ObjectHandle h : st.all_objects())
            if (cs->has_unit(st.id(h)) && cs->hardpoint_count(st.id(h)) > 0) ids.push_back(st.id(h));
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        std::vector<at::PerceptionHardPoint> one;
        for (const objects::ObjectId id : ids) {
            const TacticalBattle::Unit* u = b_->unit_by_id(id);
            combat_hard_points(*cs, id, u ? u->power : 0.0f, one);
            view_.hp_index.push_back({id, {static_cast<uint32_t>(view_.hps.size()), static_cast<uint32_t>(one.size())}});
            view_.hps.insert(view_.hps.end(), one.begin(), one.end());
        }
    }
    ALAMO_PROFILE_STEP(steps, "tac.cap.rest.hard_points");
    // Station upgrades (battle order).
    view_.upgrades.clear();
    for (const TacticalBattle::StationUpgrade& u : b_->station_upgrades()) view_.upgrades.emplace_back(u.old_station, u.new_station);
    ALAMO_PROFILE_STEP(steps, "tac.cap.rest.upgrades");
    // Skirmish production: every type the build check can accept (in types_used_, a tactical queue), per AI player
    // (the builders and can_build fact tables; can_build only where some builder lists the type).
    {
        std::vector<std::pair<int32_t, int32_t>> keys;
        if (b_->production_enabled()) {
            // #646: the candidates again only when the battle's type list grew (it is only appended to: extend_battle)
            if (hg_cand_used_ != b_->types_used().size()) {
                const objects::GameObjectTypes& types = b_->catalog()->types();
                hg_cand_.clear();
                for (const uint32_t t : b_->types_used())
                    if (t < types.size() && b_->hangar_rules().queue_of(static_cast<objects::TypeIndex>(t)) >= 0) hg_cand_.push_back(static_cast<int32_t>(t));
                std::sort(hg_cand_.begin(), hg_cand_.end());
                hg_cand_.erase(std::unique(hg_cand_.begin(), hg_cand_.end()), hg_cand_.end());
                hg_cand_used_ = b_->types_used().size();
            }
            for (int32_t p = 0; p < static_cast<int32_t>(host_->players()); ++p)
                if (controls(p))
                    for (const int32_t t : hg_cand_) keys.emplace_back(p, t);
        }
        ALAMO_PROFILE_STEP(steps, "tac.cap.rest.prod_keys");
        // #646: the builders and can_build rules' answers (tactical_builders, can_build_now) for every key, with one pass
        // over each player's objects (BattleHangarGlue::builders) and one limits check per listed key (build_check
        // answers the same for every builder that lists the type).
        std::vector<std::pair<std::pair<int32_t, int32_t>, std::vector<int32_t>>> built;
        std::vector<std::pair<std::pair<int32_t, int32_t>, bool>> can;
        const objects::ObjectStore& st = mode_->primary();
        const BattleHangarGlue rules = b_->hangar_rules();
        const BattleHangarGlue::TypeCounts counts = keys.empty() ? BattleHangarGlue::TypeCounts{} : BattleHangarGlue::type_counts(st);
        std::vector<objects::TypeIndex> ts;
        std::vector<std::vector<objects::ObjectId>> ids;
        for (size_t a = 0; a < keys.size();) {
            const int32_t p = keys[a].first;
            size_t z = a;
            ts.clear();
            for (; z < keys.size() && keys[z].first == p; ++z) ts.push_back(static_cast<objects::TypeIndex>(keys[z].second));
            rules.builders(st, p, ts, ids, &hg_rows_);
            for (size_t i = 0; i < ts.size(); ++i) {
                std::vector<int32_t> v(ids[i].begin(), ids[i].end());
                if (!v.empty()) can.emplace_back(keys[a + i], type_buildable_now(ts[i]) && rules.build_limits(st, p, ts[i], &counts) == 0);
                built.emplace_back(keys[a + i], std::move(v));
            }
            a = z;
        }
        facts_.builders.assign(std::move(built));
        facts_.can_build.assign(std::move(can));
        ALAMO_PROFILE_STEP(steps, "tac.cap.rest.production");  // builders and can_build
    }
    // Reserve entries (the drop tests) and the playable box.
    view_.reserve.clear();
    for (const TacticalBattle::Participant& q : b_->participants())
        if (q.in_reserve())
            view_.reserve.push_back({q.galactic_id, q.owner, q.type, b_->is_space() ? 0.0f : b_->drop_yaw(q.side)});
    view_.box = !b_->is_space() && b_->map().playable_box(view_.box_min, view_.box_max);
    ALAMO_PROFILE_STEP(steps, "tac.cap.rest.reserve");
}

bool BattleAi::view_line_clear(int32_t object_id, const at::Vec3f& a, const at::Vec3f& b) const {
    if (!view_.grid_valid) return true;
    // The mover: the object itself when movement has it, else a TEAM container's first live member with an entry.
    const LaneView::Unit* mover = view_unit(static_cast<objects::ObjectId>(object_id));
    if (!mover || !mover->mv) {
        mover = nullptr;
        for (const LaneView::Unit& u : view_.units)
            if (u.live && u.mv && u.container < view_.teams.size() && view_.teams[u.container].id == object_id) {
                mover = &u;
                break;
            }
        if (!mover) return true;
    }
    const uint32_t mask = mover->mask;
    return mv::walk_cells(mv::V2{a.x, a.y}, mv::V2{b.x, b.y}, [&](int32_t cx, int32_t cy) {
        const bool in = cx >= 0 && cy >= 0 && static_cast<uint32_t>(cx) < view_.grid_w && static_cast<uint32_t>(cy) < view_.grid_h;
        const uint32_t cell = in ? view_.grid_eff[static_cast<size_t>(cy) * view_.grid_w + static_cast<size_t>(cx)] : mv::kOutOfRangeCell;
        return mv::passable(cell, mask);
    });
}

bool BattleAi::view_point_fogged(int32_t player, float x, float y) const {  // FogOfWar::point_fogged, force 1
    if (!view_.fog_live) return false;
    const auto pk = std::find(view_.fog_players.begin(), view_.fog_players.end(), player);
    if (pk == view_.fog_players.end()) return false;
    const tactical::fog::FogGrid& g = view_.fog_grids[static_cast<size_t>(pk - view_.fog_players.begin())];
    return g.valid() && g.fogged_at(x, y);
}

const BattleAi::LaneView::Reserve* BattleAi::view_reserve(int32_t player, int32_t key) const {
    for (const LaneView::Reserve& r : view_.reserve)
        if (r.key == static_cast<objects::ObjectId>(key) && r.owner == player) return &r;
    return nullptr;
}

// TacticalBattle::land_drop_valid's tests 1-2 (slots in the playable box, passable for their member, not fogged) on the
// capture. [port] tier 2, lane only: the footprint and reinforcement-radius tests (3-4) run at the Reinforce's apply
// (lane_drop_valid), so a spot they refuse fails the drop instead of moving it to the next ring spot.
bool BattleAi::view_land_drop_ok(int32_t player, int32_t key, const at::Vec3f& p) const {
    if (b_->is_space() || !b_->movement_system()) return true;  // land only (as land_drop_valid)
    if (!std::isfinite(p.x) || !std::isfinite(p.y)) return false;
    const LaneView::Reserve* r = view_reserve(player, key);
    if (!r) return false;
    const objects::GameObjectTypes& types = b_->catalog()->types();
    const LandDropLayout lay = land_drop_layout(land_drop_shape(types, b_->catalog(), *b_->conflict_rules(), r->type), p.x, p.y, r->yaw);
    const auto clear = [&](const LandDropSlot& s) {
        if (view_.grid_valid) {
            const mv::UnitDesc md = mv::unit_desc_from_type(types, s.type);
            const uint32_t mask = b_->movement_system()->classes().mask(md.movement_class);
            const int32_t cx = mv::world_to_cell(s.x), cy = mv::world_to_cell(s.y);
            const bool in = cx >= 0 && cy >= 0 && static_cast<uint32_t>(cx) < view_.grid_w && static_cast<uint32_t>(cy) < view_.grid_h;
            if (!mv::passable(in ? view_.grid_eff[static_cast<size_t>(cy) * view_.grid_w + static_cast<size_t>(cx)] : mv::kOutOfRangeCell, mask))
                return false;
        }
        return !view_point_fogged(player, s.x, s.y);
    };
    return land_slots_valid(lay, view_.box, view_.box_min, view_.box_max, types.size(), clear);
}

// space_drop_ok's box, prevention and reserve tests on the capture. [port] tier 2, lane only: the fog test and the
// occupancy sweep (movement over future frames) run at the Reinforce's apply (lane_drop_valid).
bool BattleAi::view_space_drop_ok(int32_t player, int32_t key, const at::Vec3f& p) {
    if (!space_drop_inside(mode_->bounds(), p.x, p.y)) return false;
    if (prevention_hit_in(view_env(), player, p)) return false;  // the view's
    return view_reserve(player, key) != nullptr;
}

// A lane Reinforce at its apply (critical lane): the full drop test the AI's prediction left out. Space: the facing of
// the player's drop frame and the AI's sweep constant, as the ring search passes them.
bool BattleAi::lane_drop_valid(const cmd::Command& c) {
    const auto player = static_cast<int32_t>(c.header.player);
    const auto key = static_cast<int32_t>(c.payload.u("unit"));
    const at::Vec3f p{c.payload.f("x"), c.payload.f("y"), c.payload.f("z")};
    if (!b_->is_space()) return land_drop_valid(player, key, p, false);
    at::SpaceDropFrame f;
    if (!space_drop_frame(player, f)) f = at::SpaceDropFrame{};
    return space_drop_ok(player, key, p, f.entry_facing_deg, world_->space_reinforcement_sweep());
}

std::vector<at::TacticalReinforcement> BattleAi::reinforcement_pool(int32_t player) {
    lane_live_read("reinforcement_pool");
    std::vector<at::TacticalReinforcement> out;
    for (const TacticalBattle::Participant& p : b_->participants()) {
        if (!p.available_to(player)) continue;
        at::TacticalReinforcement r;
        r.key = p.galactic_id;
        r.type = static_cast<int32_t>(p.type);
        r.population = p.pop;
        r.units = static_cast<uint32_t>(b_->spawn_types(p).size());
        // --- A2 tactical: count(E) and the member match facts (AI_GALACTIC_3 §1.3) ---
        const objects::GameObjectTypes& types = mode_->types();
        const auto ti = static_cast<objects::TypeIndex>(p.type);
        if (ti < types.size()) {
            const auto members = types.get(ti, objects::tags::Company_Units);
            const auto n = static_cast<int32_t>(members.size());
            if (n > 0) {
                const objects::TypeIndex m = types.resolve_name(members[0]);
                if (m != objects::kNone && m < types.size()) {
                    r.member_type = static_cast<int32_t>(m);
                    r.member_create_team = types.get(m, objects::tags::Create_Team);
                }
                const int32_t squad = std::max(1, types.get(ti, objects::tags::Max_Squad_Size));
                r.count = r.member_create_team ? (n + squad - 1) / squad : n;
            }
        }
        // --- end A2 tactical ---
        out.push_back(r);
    }
    return out;
}

bool BattleAi::can_reinforce(int32_t player) {
    lane_live_read("can_reinforce");
    if (b_->finished()) return false;
    // #1173: the player's own side - the defender 0, the attacker 1, or a skirmish map's slot side 2.. (as
    // player_drop_yaw). Any other player (a third party) has none and cannot reinforce.
    for (uint8_t s = 0; s < b_->side_count(); ++s)
        if (b_->side_player(s) == player) return b_->retreat_side() != static_cast<int32_t>(s);
    return false;
}

// --- A2 tactical: tactical population caps (AI_GALACTIC_3 §3.3) [H]: space = the faction's Space_Tactical_Unit_Cap;
// land campaign battle = Max_Ground_Forces_On_Planet for the defender, min(that, capacity) for any other player, where
// capacity = Base_Population_Capacity + Σ Additional_Population_Capacity of the player's live objects in the battle
// (the reinforcement points it holds). t50: a land skirmish is min(capacity, Land_Skirmish_Unit_Cap_By_Player_Count at the player
// count), the capacity counting the player's and its allies' objects (§3.3 / §3.3 "plus, in skirmish, those of allied players"). ---
float BattleAi::population_cap(int32_t player) {
    lane_live_read("population_cap");
    const auto& ps = b_->galaxy()->players();
    const uint32_t f = player >= 0 && static_cast<size_t>(player) < ps.size() ? ps[static_cast<size_t>(player)].faction : galactic::kNoIndex;
    if (b_->is_space()) return b_->conflict_rules()->faction(f).space_unit_cap;
    return b_->land_population_cap(player, mode_->primary(), mode_->types());  // #1039: one rule with the HUD's read
}

// §3.2: Σ population shares of the player's live battle objects [port, space: per galactic participant, charged once], then
// (int)sum + 1 when the fraction exceeds Allow_Reinforcement_Percentage_Normalized (shipped 0.0: any fraction rounds up).
float BattleAi::population_used(int32_t player) {
    lane_live_read("population_used");
    return b_->population_used(player);  // #1168: the battle's count (land list sum BKG1_RE_ANSWERS §7.1, space per participant), rounded
}

float BattleAi::type_population(int32_t type) const {  // pop(T, mode) 0x373500
    const objects::GameObjectTypes& types = mode_->types();
    if (type < 0 || static_cast<size_t>(type) >= types.size()) return 0.0f;
    const auto ti = static_cast<objects::TypeIndex>(type);
    const objects::IntTag& tag = b_->is_space() ? objects::tags::Space_Override_Population_Value : objects::tags::Land_Override_Population_Value;
    if (!types.get_string(ti, tag).empty() && types.get(ti, tag) >= 0) return static_cast<float>(types.get(ti, tag));
    return static_cast<float>(types.get(ti, objects::tags::Population_Value));
}

// Skirmish station production: the player's live objects whose builder list (their faction row of
// Tactical_Buildable_Objects_Multiplayer) holds `type`, ascending id; {} in campaign / land battles (§1.11).
// skai t17 (STATION_HANGARS_SOUND §1.2 steps 7-8): the build queue of an upgraded station goes on at its successor; follow
// the battle's upgrade records (battle order) from `id` to the last station, -1 when `id` was never upgraded or the last
// one is gone.
int32_t BattleAi::replaced_builder_in(const FactEnv& env, int32_t id) const {
    int32_t cur = id;
    bool moved = false;
    env.each_upgrade([&](objects::ObjectId from, objects::ObjectId to) {
        if (static_cast<int32_t>(from) == cur) {
            cur = static_cast<int32_t>(to);
            moved = true;
        }
    });
    return moved && env.st.alive(env.st.find(static_cast<objects::ObjectId>(cur))) ? cur : -1;
}

std::vector<int32_t> BattleAi::tactical_builders(int32_t player, int32_t type) {
    std::vector<int32_t> out;
    lane_live_read("tactical_builders");
    if (!b_->production_enabled() || type < 0) return out;
    const objects::ObjectStore& st = mode_->primary();
    const BattleHangarGlue rules = b_->hangar_rules();
    for (const objects::ObjectHandle h : st.owned_by(player)) {
        if (!st.active(h)) continue;
        const objects::ObjectId id = st.id(h);
        if (rules.build_check(st, player, id, static_cast<objects::TypeIndex>(type)) != 1) out.push_back(static_cast<int32_t>(id));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Every battle (#662: 0x727d30 checks through 0x497140 with no skirmish test [H]): not Cinematic_Object_Only, a price
// (tactical_price: the campaign price in a campaign battle), and some builder passes the Production checks now (list /
// faction row, prerequisites, Build_Limit_Current_For_All_Allies). Credits are the PotentialPlan's own check.
// can_build_now's type tests (#646: also the capture's)
bool BattleAi::type_buildable_now(objects::TypeIndex t) const {
    const objects::GameObjectTypes& types = b_->catalog()->types();
    return t < types.size() && !types.get(t, objects::tags::Cinematic_Object_Only) && b_->tactical_price(t) > 0;
}

bool BattleAi::can_build_now(int32_t player, int32_t type) {
    lane_live_read("can_build_now");
    if (!b_->production_enabled() || type < 0) return false;
    const auto t = static_cast<objects::TypeIndex>(type);
    if (!type_buildable_now(t)) return false;
    const BattleHangarGlue rules = b_->hangar_rules();
    if (!rules.type_buildable(player, t) || !rules.type_priced(t)) return false;
    ensure_type_facts();
    const objects::ObjectStore& st = mode_->primary();
    for (const objects::ObjectHandle h : st.owned_by(player)) {
        if (!st.active(h) || !type_facts(st.type(h)).builder) continue;
        if (rules.build_check(st, player, st.id(h), t) == 0) return true;
    }
    return false;
}

std::vector<uint8_t> BattleAi::can_build_each(int32_t player, std::span<const int32_t> types) {
    lane_live_read("can_build_each");
    std::vector<uint8_t> out(types.size(), 0);
    if (!b_->production_enabled() || types.empty()) return out;
    std::vector<objects::TypeIndex> ts;
    ts.reserve(types.size());
    for (const int32_t t : types) ts.push_back(t < 0 ? objects::kNone : static_cast<objects::TypeIndex>(t));
    const objects::ObjectStore& st = mode_->primary();
    const BattleHangarGlue rules = b_->hangar_rules();
    const BattleHangarGlue::TypeCounts counts = BattleHangarGlue::type_counts(st);
    std::vector<std::vector<objects::ObjectId>> builders;
    rules.builders(st, player, ts, builders, &hg_rows_);
    for (size_t i = 0; i < ts.size(); ++i)
        out[i] = !builders[i].empty() && type_buildable_now(ts[i]) && rules.build_limits(st, player, ts[i], &counts) == 0 ? 1 : 0;
    return out;
}
// --- end A2 tactical ---


// --- A2 tactical: build pads (L1_S4_REMAINING §3.6; TacticalBattle pads, tactical_battle_pads.cpp) ---------------

namespace {
bool pad_name_equal(std::string_view a, std::string_view b) {
    while (!a.empty() && (a.front() == ' ' || a.front() == '\t')) a.remove_prefix(1);
    while (!a.empty() && (a.back() == ' ' || a.back() == '\t')) a.remove_suffix(1);
    return ai::ai_iequal(a, b);
}
}  // namespace


// The pads `player` can build on: live TACTICAL_BUILD_OBJECTS objects owned by the player or an ally (0x39a2c0, relation
// 0: never a Neutral-owned pad), empty, unblocked, cooldown over, ascending id [M: the free store's pad table +0xE8
// order, a hash map in the original - AI_TACTICAL §7.5.1 asks a defined order]; accepts = the UC types of the pad type's Tactical_Buildable_Objects_Campaign
// row for the player's faction (S10 battles are campaign battles, as pad_build).
std::vector<at::TacticalPad> BattleAi::build_pads_in(const FactEnv& env, int32_t player) const {
    std::vector<at::TacticalPad> out;
    const objects::ObjectStore& st = env.st;
    const std::vector<CaptureInfluencer> influencers = capture_influencers(st);  // once for every pad
    const objects::GameObjectTypes& types = mode_->types();
    const std::string faction = env.faction(player);
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.alive(h) || !st.has_behavior(h, kBuildObjects)) continue;
        const objects::ObjectId id = st.id(h);
        // TacticalBuild Setup A (AI_GALACTIC_3 §1.7): friendly / visible, empty and unblocked (0x42e400), cooldown over.
        if (pad_check(env, player, static_cast<int32_t>(id), influencers) != at::PadCheck::Ok) continue;
        at::TacticalPad p;
        p.id = id;
        const Vec3 q = st.position(h);
        p.position = {q.x, q.y, q.z};
        bool in_row = false;
        for (const std::string_view tok : types.get_list(st.type(h), b_->buildable_list_tag())) {
            const objects::TypeIndex t = types.resolve_name(tok);
            if (t == objects::kNone || t >= types.size()) {
                in_row = pad_name_equal(tok, faction);
                continue;
            }
            if (in_row && std::find(p.accepts.begin(), p.accepts.end(), static_cast<int32_t>(t)) == p.accepts.end())
                p.accepts.push_back(static_cast<int32_t>(t));
        }
        if (!p.accepts.empty()) out.push_back(std::move(p));
    }
    std::sort(out.begin(), out.end(), [](const at::TacticalPad& a, const at::TacticalPad& b) { return a.id < b.id; });
    return out;
}

// Build / Build_All's three refusals (AI_TACTICAL §7.5): not friendly (0x39a2c0: relation 0 to the pad owner; no
// visibility test, corrected q6 t19), game rules (0x42e400: empty and no live non-allied Influences_Capture_Point object
// without BASE_SHIELD / DUMMY_GROUND_STRUCTURE within the pad type's Capture_Point_Radius, 3-D), rebuild cooldown (0x42daf0).
at::PadCheck BattleAi::build_pad_check_in(const FactEnv& env, int32_t player, int32_t pad) const {
    return pad_check(env, player, pad, capture_influencers(env.st));
}

// TypeFacts (built before any pad query) instead of the lazily filled memo, so the AI lane can read it.
bool BattleAi::influences_capture(objects::TypeIndex t) const { return t < mode_->types().size() && type_facts(t).influences_capture; }


std::vector<BattleAi::CaptureInfluencer> BattleAi::capture_influencers(const objects::ObjectStore& st) const {
    std::vector<CaptureInfluencer> out;
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.alive(h) && influences_capture(st.type(h))) out.push_back({h, st.owner(h), st.position(h)});
    return out;
}

at::PadCheck BattleAi::pad_check(const FactEnv& env, int32_t player, int32_t pad, const std::vector<CaptureInfluencer>& influencers) const {
    const objects::ObjectStore& st = env.st;
    const objects::GameObjectTypes& types = mode_->types();
    const objects::ObjectHandle ph = pad >= 0 ? st.find(static_cast<objects::ObjectId>(pad)) : objects::ObjectHandle{};
    if (!st.alive(ph) || !st.has_behavior(ph, kBuildObjects)) return at::PadCheck::NotFriendlyOrVisible;
    const int32_t owner = st.owner(ph);
    // q6 t19 (AI_TACTICAL §7.5 / §7.5.1): 0x39a2c0 = relation(player -> pad owner) == 0 ("location is no longer friendly");
    // a Neutral-owned pad (relation 2) is never reserved or built. There is no visibility test here (the player build path
    // 0x42edf0, TacticalBattle::tactical_build, still refuses a pad under the player's fog).
    if (owner < 0 || !env.allied(player, owner)) return at::PadCheck::NotFriendlyOrVisible;
    if (env.pad_contents(static_cast<objects::ObjectId>(pad)) != objects::kNoObjectId) return at::PadCheck::Blocked;
    const objects::TypeIndex pt = st.type(ph);
    const double r = pt < types.size() ? static_cast<double>(types.get(pt, objects::tags::Capture_Point_Radius)) : 0.0;
    const Vec3 pp = st.position(ph);
    for (const CaptureInfluencer& x : influencers) {
        if (x.h == ph) continue;
        // q6 t19 rule 0x42e400 (AI_TACTICAL §7.5.1): every live Influences_Capture_Point object not allied with the pad owner
        // blocks, Neutral-owned ones included, unless it has BASE_SHIELD or DUMMY_GROUND_STRUCTURE [port: battle units only,
        // see pad_rule_blocker].
        if (!env.rule_blocker(x.h, owner)) continue;
        const Vec3 q = x.position;
        const double dx = static_cast<double>(q.x) - pp.x, dy = static_cast<double>(q.y) - pp.y, dz = static_cast<double>(q.z) - pp.z;
        if (dx * dx + dy * dy + dz * dz <= r * r) return at::PadCheck::Blocked;
    }
    if (env.in_cooldown(static_cast<objects::ObjectId>(pad)))
        return at::PadCheck::RebuildCooldown;
    return at::PadCheck::Ok;
}
// --- end A2 tactical ---

// --- battle host follow-up: TEAM order expansion, opportunity targets, HIJACK -----------------------------------------

// ---- space TF.Reinforce ring search (header) ----
bool BattleAi::space_drop_frame(int32_t player, at::SpaceDropFrame& out) {
    lane_live_read("space_drop_frame");
    out.entry_facing_deg = b_->space_drop_facing_deg(player);  // #1169: the facing the battle's drop test sweeps along
    const tactical::Aabb& bb = mode_->bounds();
    out.has_box = true;
    out.min_x = bb.min.x;
    out.min_y = bb.min.y;
    out.max_x = bb.max.x;
    out.max_y = bb.max.y;
    return true;
}

bool BattleAi::prevention_hit_in(const FactEnv& env, int32_t player, const at::Vec3f& p) const {
    // with the lane view, the snapshot store and the captured relations (think() never reads the battle)
    return space_drop_prevented(env.st, mode_->types().size(), player, p.x, p.y,
                                [&](objects::TypeIndex t) { return type_facts(t).reinforcement_prevention_radius; },
                                [&](int32_t a, int32_t b) { return env.enemy(a, b); });
}

bool BattleAi::base_alive_in(const FactEnv& env, int32_t player) const {
    if (!b_->config().skirmish) return true;  // 0x28afb0: the rule is the skirmish's
    // with the lane view, the snapshot store and the captured alliance table (think() never reads the battle)
    const objects::ObjectStore& st = env.st;
    const auto allied = [&](int32_t o) { return o == player || env.allied(player, o); };
    static const objects::BehaviorTypeId kStarBase = objects::behavior_type_id("DUMMY_STAR_BASE");
    if (kStarBase == objects::kNoBehavior) return true;
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.active(h) || !st.has_behavior(h, kStarBase)) continue;
        const int32_t o = st.owner(h);
        if (o >= 0 && allied(o)) return true;
    }
    return false;
}

bool BattleAi::space_drop_ok(int32_t player, int32_t key, const at::Vec3f& p, float facing_deg, float sweep) {
    lane_live_read("space_drop_ok");
    // #1169: the battle's one space drop test (the human command and the HUD preview run it too)
    return b_->space_drop_valid(*mode_, player, static_cast<objects::ObjectId>(key), p.x, p.y, facing_deg, sweep);
}

// ---- a1g t04 follow-up: land TF.Reinforce drop validity (header; TACTICAL_GAPS §4.2.1) ----
bool BattleAi::land_drop_valid(int32_t player, int32_t key, const at::Vec3f& p, bool human) {
    return b_->land_drop_valid(*mode_, player, static_cast<objects::ObjectId>(key), p.x, p.y, human, use_reinforcement_points_);  // a1h t06
}

std::vector<at::OpportunityTargetEvent> BattleAi::opportunity_targets() {
    std::vector<at::OpportunityTargetEvent> out;
    std::vector<std::pair<uint64_t, int32_t>> now;
    const tc::CombatSystem& c = *b_->combat_system();
    for (const TacticalBattle::Unit& u : b_->units()) {
        if (!u.alive || u.retreated || !c.has_unit(u.id)) continue;
        for (uint32_t k = 0; k < c.hardpoint_count(u.id) && k < 256; ++k) {
            const tc::ObjectId t = c.hardpoint_opportunity_target(u.id, k);
            if (t == tc::kNoObject) continue;
            const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(u.id)) << 8) | k;
            now.emplace_back(key, t);
            const auto it = std::lower_bound(opp_prev_.begin(), opp_prev_.end(), key,
                                             [](const std::pair<uint64_t, int32_t>& e, uint64_t v) { return e.first < v; });
            if (it != opp_prev_.end() && it->first == key && it->second == t) continue;  // same target as before
            if (!c.alive(t)) continue;
            at::OpportunityTargetEvent e;
            e.owner = u.container != 0xFFFFFFFFu ? b_->containers()[u.container].id : u.id;  // signal to the team object
            e.target = t;
            e.hardpoint_type = static_cast<int32_t>(c.hardpoint_kind(u.id, k));
            out.push_back(e);
        }
    }
    opp_prev_ = std::move(now);  // ascending (units ascending id, hard points ascending)
    return out;
}

std::vector<at::AttackStateSignal> BattleAi::attack_state_signals() {
    std::vector<at::AttackStateSignal> out;
    for (const tc::AttackStateEvent& e : b_->combat_system()->attack_state_events()) out.push_back({e.unit, e.target, e.hardpoint});
    return out;
}

// skai t15 (SKAI_T15_UNIT_DAMAGED §1.1-§1.5, §3 [H]): Take_Damage's tail hands each applied damage instance to the UNIT_AI
// behaviour of the victim, else of its container (0x3ab23b), which raises signal 0x18 {attacker, deliberate}. Gates: a
// resolvable live attacker; health and the pre-shield amount > 0 (a hit the shield takes whole still counts); a killing
// blow on the UNIT_AI holder raises nothing. No owner, structure, amount or cooldown filter. attacker = the shooter, a
// TEAM member replaced by its container (0x39b1a0); deliberate = its current attack target, formation target first
// (0x397a40), is the unit. [port] a target that names the hit member of the holder's team counts as the holder.
// [port] land only for now (2026-11-16): the space task forces get it with lane skai-b's space work.
std::vector<at::UnitDamagedSignal> BattleAi::unit_damaged_signals() {
    std::vector<at::UnitDamagedSignal> out;
    if (b_->is_space() || !b_->combat_system()) return out;
    const objects::ObjectStore& st = mode_->primary();
    const tc::CombatSystem& c = *b_->combat_system();
    for (const tc::DamageEvent& e : c.damage_events()) {
        if (e.source == tc::kNoObject || !(e.after_multipliers > 0.0f)) continue;
        const objects::ObjectHandle sh = st.find(static_cast<objects::ObjectId>(e.source));
        const objects::ObjectHandle vh = st.find(static_cast<objects::ObjectId>(e.victim));
        if (!st.alive(sh) || !st.alive(vh)) continue;
        // the UNIT_AI holder: the victim, else its container
        objects::ObjectId holder = objects::kNoObjectId;
        if (st.has_behavior(vh, kUnitAi)) {
            if (e.killed) continue;  // the killing blow on the holder
            holder = static_cast<objects::ObjectId>(e.victim);
        } else if (const TacticalBattle::Unit* vu = b_->unit_by_id(static_cast<objects::ObjectId>(e.victim));
                   vu && vu->container != 0xFFFFFFFFu) {
            const objects::ObjectId cid = b_->containers()[vu->container].id;
            const objects::ObjectHandle ch = st.find(cid);
            if (st.alive(ch) && st.has_behavior(ch, kUnitAi)) holder = cid;
        }
        if (holder == objects::kNoObjectId) continue;
        auto attacker = static_cast<objects::ObjectId>(e.source);
        if (const TacticalBattle::Unit* su = b_->unit_by_id(attacker); su && su->container != 0xFFFFFFFFu &&
                                                                       b_->containers()[su->container].team)
            attacker = b_->containers()[su->container].id;
        tc::ObjectId aim = tc::kNoObject;
        if (c.has_unit(e.source)) {
            aim = c.attack_goal(e.source);
            if (aim == tc::kNoObject) aim = c.current_target(e.source);
        }
        const bool deliberate = aim != tc::kNoObject && (static_cast<objects::ObjectId>(aim) == holder || aim == e.victim);
        out.push_back({static_cast<int32_t>(holder), static_cast<int32_t>(attacker), deliberate});
    }
    return out;
}

at::TacticalReinforcement BattleAi::hijack_unit(int32_t player, int32_t type, bool steal) {
    at::TacticalReinforcement fail;
    // ref5 t06 [port] tier 2, lane only: the spawn writes the parent galaxy and its answer is the new pool entry, so off the
    // critical lane HIJACK_UNIT fails (Production_Failed) instead.
    if (lane_view()) return fail;
    lane_live_read("hijack_unit");
    facts_.wrote();  // ref5 t07
    GalacticMode* gm = host_->galactic_mode();
    if (b_->finished() || !gm || !gm->sim() || type < 0 || !b_->can_add_reserve(static_cast<uint32_t>(type))) return fail;
    galactic::GalacticSim& gs = *gm->sim();
    const PlanetIndex planet = b_->request().info.planet;  // step 1: the destination is the battle planet
    const bool hero = b_->conflict_rules()->type(static_cast<uint32_t>(type)).hero;
    const objects::ObjectHandle h = gs.magic_spawn(player, planet, static_cast<uint32_t>(type), steal, hero);  // steps 2-4
    if (!gs.store().alive(h)) return fail;
    // Step 5: a unit created on the surface launches into the orbit fleet (op 4 + form; FAILED when blockaded).
    const auto& surface = gs.planets()[planet].surface;
    if (std::find(surface.begin(), surface.end(), h) != surface.end()) {
        const objects::ObjectHandle one[] = {h};
        if (gs.ai_blockaded(planet) || gs.launch_units(player, planet, one) != cmd::RejectReason::None) return fail;
    }
    if (!b_->add_reserve(h, player)) return fail;
    const auto key = static_cast<int32_t>(gs.store().id(h));
    for (const at::TacticalReinforcement& r : reinforcement_pool(player))
        if (r.key == key) return r;
    return fail;
}
// --- end battle host ---

// S7 t15 A1: the tick's signal 0x29 list (BattleRecords::ability_finished_events).
std::vector<int32_t> BattleAi::ability_finished() {
    const std::span<const objects::ObjectId> ids = b_->records().ability_finished_events();
    return std::vector<int32_t>(ids.begin(), ids.end());
}

bool BattleAi::movement_locked(int32_t object_id) {
    lane_live_read("movement_locked");
    return object_id >= 0 && b_->movement_locked(object_id);
}

bool BattleAi::reinforce_in_flight(int32_t player, int32_t key) {
    lane_live_read("reinforce_in_flight");
    return landing_in_flight(player, key);
}

bool BattleAi::landing_in_flight(int32_t player, int32_t key) const {
    for (const TacticalBattle::Landing& l : b_->landings()) {
        const TacticalBattle::Participant& p = b_->participants()[l.participant];
        if (l.timed && l.state != 3 && p.owner == player && p.galactic_id == key) return true;
    }
    for (const TacticalBattle::ArrivalRec& r : b_->arrivals()) {  // a space reinforcement still arriving
        if (r.reinforce < 0 || static_cast<size_t>(r.reinforce) >= b_->participants().size()) continue;
        const TacticalBattle::Participant& p = b_->participants()[static_cast<size_t>(r.reinforce)];
        if (p.owner == player && p.galactic_id == key) return true;
    }
    return false;
}

std::vector<ai::tactical::TacticalAiHost::ProductionCompleted> BattleAi::production_completed() {
    std::vector<ai::tactical::TacticalAiHost::ProductionCompleted> out;
    for (const TacticalBattle::ProductionDone& d : b_->records().production_done()) out.push_back({d.player, static_cast<int32_t>(d.type)});
    return out;
}

std::vector<ai::tactical::ReinforcementsUnloaded> BattleAi::reinforcements_unloaded() {
    std::vector<ai::tactical::ReinforcementsUnloaded> out;
    for (const TacticalBattle::LandingUnload& rec : b_->records().landings_unloaded()) {
        ai::tactical::ReinforcementsUnloaded r;
        r.player = rec.owner;
        r.key = rec.galactic_id;
        r.units.assign(rec.units.begin(), rec.units.end());
        out.push_back(std::move(r));
    }
    for (ai::tactical::ReinforcementsUnloaded& r : lane_unloaded_) out.push_back(std::move(r));  // sp3 slice 4d
    lane_unloaded_.clear();
    return out;
}
// The Weather_Category of every type, resolved once per type table: weather_category_[type] indexes weather_categories_.
void BattleAi::resolve_weather_categories() {
    const objects::GameObjectTypes& types = b_->catalog()->types();
    if (weather_category_.size() == types.size()) return;
    weather_category_.assign(types.size(), -1);
    weather_categories_.clear();
    for (size_t t = 0; t < types.size(); ++t) {
        const std::string_view c = types.get(static_cast<objects::TypeIndex>(t), objects::tags::Weather_Category);
        const auto it = std::find(weather_categories_.begin(), weather_categories_.end(), c);
        weather_category_[t] = static_cast<int32_t>(it - weather_categories_.begin());
        if (it == weather_categories_.end()) weather_categories_.emplace_back(c);
    }
}

float BattleAi::sight_weather_factor(int32_t type, int32_t) {
    lane_live_read("sight_weather_factor");
    if (b_->is_space() || type < 0) return 1.0f;
    resolve_weather_categories();  // the cached category, not a per-call type string lookup
    if (static_cast<size_t>(type) >= weather_category_.size()) return 1.0f;
    const int32_t c = weather_category_[static_cast<size_t>(type)];
    return c < 0 ? 1.0f : b_->weather().sight_modifier(weather_categories_[static_cast<size_t>(c)]);
}

// The world takes each list right before it handles it, or all at publish.
void BattleAi::frame_events(uint32_t kinds, at::FrameEvents& out) {
    if (kinds & at::FrameEvents::kOpportunity) out.opportunity = opportunity_targets();
    if (kinds & at::FrameEvents::kAttackStates) out.attack_states = attack_state_signals();
    if (kinds & at::FrameEvents::kDamaged) out.damaged = unit_damaged_signals();
    if (kinds & at::FrameEvents::kAbilityFinished) out.ability_finished = ability_finished();
    if (kinds & at::FrameEvents::kAbilityAvailability) {
        out.ability_availability.clear();
        for (const auto& e : b_->records().ability_availability())
            out.ability_availability.push_back({e.id, tactical::abilities::ability_type_info(e.type).name, e.cancelled});
    }
    if (kinds & at::FrameEvents::kUnloaded) out.unloaded = reinforcements_unloaded();
    if (kinds & at::FrameEvents::kProduced) out.produced = production_completed();
    if (kinds & at::FrameEvents::kWeaponsOnline) {
        namespace ta = tactical::abilities;
        out.weapons_online.clear();
        const auto& weapons = b_->special_weapons();
        // FoC 0x492010: only SPECIAL_WEAPON with a nonzero timer. Lobbing weapons share Ready feedback.
        for (const auto& e : b_->records().special_weapon_events())
            if (e.kind == ta::SwEventKind::Ready && (weapons.kinds(e.id) & ta::kSwSpecialWeapon) && weapons.ready_frame(e.id) != 0)
                out.weapons_online.push_back(e.id);
    }
}

// one rule per fact family, read from the battle. A FactTable family's lane answer is the same rule's answer at
// the capture; a FactQuery family's lane answer reads the capture (FactEnv view, or the view_* tests: partial for the drop
// tests, whose rest runs at the apply, lane_drop_valid).
void BattleAi::wire_facts() {
    using Key2 = std::pair<int32_t, int32_t>;
    at::BattleFacts& f = facts_;
    f.pool.set_rule([this](const int32_t& p) { return reinforcement_pool(p); });
    f.reinforce_ok.set_rule([this](const int32_t& p) { return can_reinforce(p); });
    f.pop_cap.set_rule([this](const int32_t& p) { return population_cap(p); });
    f.pop_used.set_rule([this](const int32_t& p) { return population_used(p); });
    f.drop_frame.set_rule([this](const int32_t& p) -> std::optional<at::SpaceDropFrame> {
        at::SpaceDropFrame d;
        if (!space_drop_frame(p, d)) return std::nullopt;
        return d;
    });
    f.locked.set_rule([this](const int32_t& id) { return movement_locked(id); });
    f.in_flight.set_rule([this](const Key2& k) { return reinforce_in_flight(k.first, k.second); });
    f.builders.set_rule([this](const Key2& k) { return tactical_builders(k.first, k.second); });
    f.can_build.set_rule([this](const Key2& k) { return can_build_now(k.first, k.second); });
    f.can_build_live_each = [this](int32_t p, std::span<const int32_t> types) { return can_build_each(p, types); };
    f.pads.live = [this](int32_t p) {
        ensure_type_facts();
        lane_live_read("build_pads");
        return build_pads_in(live_env(), p);
    };
    f.pads.snapshot = [this](int32_t p) { return build_pads_in(view_env(), p); };
    f.pad_check.live = [this](int32_t p, int32_t pad, int32_t) {
        ensure_type_facts();
        lane_live_read("build_pad_check");
        return build_pad_check_in(live_env(), p, pad);
    };
    f.pad_check.snapshot = [this](int32_t p, int32_t pad, int32_t) { return build_pad_check_in(view_env(), p, pad); };
    f.prevention.live = [this](int32_t p, at::Vec3f pt) {
        ensure_type_facts();
        lane_live_read("space_prevention_hit");
        return prevention_hit_in(live_env(), p, pt);
    };
    f.prevention.snapshot = [this](int32_t p, at::Vec3f pt) { return prevention_hit_in(view_env(), p, pt); };
    f.base_alive.live = [this](int32_t p) {
        lane_live_read("space_reinforce_base_alive");
        return base_alive_in(live_env(), p);
    };
    f.base_alive.snapshot = [this](int32_t p) { return base_alive_in(view_env(), p); };
    f.replaced.live = [this](int32_t id) {
        lane_live_read("replaced_builder");
        return replaced_builder_in(live_env(), id);
    };
    f.replaced.snapshot = [this](int32_t id) { return replaced_builder_in(view_env(), id); };
    f.space_drop.live = [this](int32_t p, int32_t key, at::Vec3f pt, float facing, float sweep) { return space_drop_ok(p, key, pt, facing, sweep); };
    f.space_drop.snapshot = [this](int32_t p, int32_t key, at::Vec3f pt, float, float) { return view_space_drop_ok(p, key, pt); };
    f.land_drop.live = [this](int32_t p, int32_t key, at::Vec3f pt) {
        lane_live_read("land_drop_ok");
        return land_drop_valid(p, key, pt, false);
    };
    f.land_drop.snapshot = [this](int32_t p, int32_t key, at::Vec3f pt) { return view_land_drop_ok(p, key, pt); };
    f.line_clear.live = [this](int32_t id, at::Vec3f a, at::Vec3f b) { return attack_position_line_clear(id, a, b); };
    f.line_clear.snapshot = [this](int32_t id, at::Vec3f a, at::Vec3f b) { return b_->is_space() || view_line_clear(id, a, b); };
    f.weather.live = [this](int32_t type, int32_t id) { return sight_weather_factor(type, id); };
    f.weather.snapshot = [this](int32_t type, int32_t) {  // the categories were resolved at the capture
        if (type < 0 || static_cast<size_t>(type) >= weather_category_.size()) return 1.0f;
        const int32_t c = weather_category_[static_cast<size_t>(type)];
        return c < 0 ? 1.0f : view_.weather_sight[static_cast<size_t>(c)];
    };
    f.damage_live = &b_->damage_tracking();
    f.contrast_table = &b_->conflict_rules()->contrast;
}

}  // namespace alamo::sim
