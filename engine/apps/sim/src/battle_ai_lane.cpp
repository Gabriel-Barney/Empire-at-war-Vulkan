#include "alamo/sim/battle_ai.hpp"

#include <algorithm>
#include <utility>

#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

void LaneHostWrites::bind_movement(lua::ScriptHooks& k, Store store) {
    const auto unit = [store](Handle h) {
        const auto& st = store();
        const auto id = st.exists(h) ? st.id(h) : objects::kNoObjectId;
        const Handle found = st.find(id);
        return Write{.owner = st.exists(found) ? st.owner(found) : -1, .ids = {id}};
    };
    bind(HostOp::Teleport, k.teleport, [unit](auto queue, Handle h, Vec3 p, Vec3 facing) {
        auto w = unit(h);
        w.p = p;
        w.q = facing;
        queue(std::move(w));
    }, [](auto& live, const Write& w, Handle h, const auto&) { live(h, w.p, w.q); });
    bind(HostOp::FirstLock, k.movement_first_lock, [unit](auto queue, Handle h) { queue(unit(h)); },
         [](auto& live, const Write&, Handle h, const auto&) { live(h); });
    bind(HostOp::FaceImmediate, k.face_immediate, [unit](auto queue, Handle h, Vec3 facing) {
        auto w = unit(h);
        w.p = facing;
        queue(std::move(w));
    }, [](auto& live, const Write& w, Handle h, const auto&) { live(h, w.p); });
}

void LaneHostWrites::bind_strikes(lua::ScriptHooks& k) {
    bomb_avail_.set_rule(std::move(k.bombing_run_available));
    bombard_avail_.set_rule(std::move(k.bombardment_available));
    k.bombing_run_available = [this](int32_t p) { return bomb_avail_.get(thinking_(), p) != 0; };
    k.bombardment_available = [this](int32_t p) { return bombard_avail_.get(thinking_(), p) != 0; };
    bind(HostOp::Bombard, k.orbital_bombardment, [this](auto queue, int32_t player, Vec3 p) {
        queue({.owner = player, .p = p});
        return bombard_avail_.get(true, player) != 0;
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle, const objects::ObjectStore&) {
        live(w.owner, w.p);
    });
    bind(HostOp::BombingRun, k.bombing_run, [this](auto queue, int32_t player, Vec3 p) {
        queue({.owner = player, .p = p});
        return bomb_avail_.get(true, player) != 0;
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle, const objects::ObjectStore&) {
        live(w.owner, w.p);
    });
    const auto toggle = [](auto queue, int32_t player, bool on) { queue({.on = on, .owner = player}); };
    const auto apply_toggle = [](auto& live, const Write& w, Handle, const auto&) { live(w.owner, w.on != 0); };
    bind(HostOp::BombingDisabled, k.set_bombing_run_disabled, toggle, apply_toggle);
    bind(HostOp::BombardDisabled, k.set_bombardment_disabled, toggle, apply_toggle);
    bind(HostOp::RemoveBombard, k.remove_bombardment, toggle, apply_toggle);
}

void LaneHostWrites::capture_strikes(const std::vector<int32_t>& players) {
    bomb_avail_.capture(players);
    bombard_avail_.capture(players);
}

void LaneHostWrites::bind_environment(lua::ScriptHooks& k) {
    bind(HostOp::ForceWeather, k.force_weather, [](auto queue) {
        queue({});
        return true;
    }, [](auto& live, const lua::LaneWrite&, objects::ObjectHandle, const objects::ObjectStore&) {
        live();
    });
    bind(HostOp::SetEnvironment, k.set_new_environment, [](auto queue, int32_t index) {
        queue({.value = index});
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle, const objects::ObjectStore&) {
        live(w.value);
    });
    bind(HostOp::SetCinematicEnvironment, k.set_cinematic_environment, [](auto queue, bool on) {
        queue({.on = on, .value = 0});
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle, const objects::ObjectStore&) {
        live(w.on != 0);
    });
}

LaneHostWrites::FogWriter LaneHostWrites::bind_fog(Store store, Handler reveal, Handler temporary, Handler disable) {
    // The Lua fog bridge uses 1, 2, 3. Keep that mapping beside the saved op and its live handler.
    const auto route = [this](HostOp op, Handler handler) {
        effect(op, std::move(handler));
        return op;
    };
    const HostOp all = route(HostOp::FogRevealAll, std::move(reveal));
    const HostOp temp = route(HostOp::FogTempReveal, std::move(temporary));
    const HostOp rendering = route(HostOp::FogDisableRendering, std::move(disable));
    return [this, store, all, temp, rendering](uint8_t op, int32_t player, Handle h, float value) {
        if (!thinking_()) return;
        Write w;
        w.owner = player;
        if (op == 2) {
            const auto& st = store();
            w.ids = {st.exists(h) ? st.id(h) : objects::kNoObjectId};
        }
        w.seconds = value;
        send(op == 1 ? all : op == 2 ? temp : rendering, std::move(w));
    };
}

void LaneHostWrites::bind_switch(HostOp op, Switch* hook, Store store, Handler apply_live) {
    effect(op, std::move(apply_live));
    if (!hook) return;  // Restored batches can arrive even without a worker.
    *hook = [this, store, op, live = std::move(*hook)](Handle h, bool on) {
        if (!thinking_()) return live ? live(h, on) : void();
        const auto& st = store();
        const auto id = st.exists(h) ? st.id(h) : objects::kNoObjectId;
        send(op, {.on = on, .owner = st.exists(h) ? st.owner(h) : -1, .ids = {id}});
    };
}

void BattleAi::wrap_lane_hooks() {
    lua::ScriptHooks& k = script_hooks_;
    // The AI VMs' handles are the snapshot store's: ids for the records and the queued writes.
    auto vid = [this](objects::ObjectHandle h) {
        const objects::ObjectStore& vs = world_->view_store();
        return vs.exists(h) ? vs.id(h) : objects::kNoObjectId;
    };
    host_writes_.connect([this] { return lane_view(); }, [this](const lua::LaneWrite& w) { queue_lane_write(w); });
    auto owner_of = [this](objects::ObjectId id) {
        const objects::ObjectStore& vs = world_->view_store();
        const objects::ObjectHandle h = vs.find(id);
        return vs.exists(h) ? vs.owner(h) : -1;
    };
    // ---- reads (the fact tables l1_ ... answer live or from the capture, by lane_view()) ----
    {
        const TacticalBattle* bt = b_;
        l1_.set_rule([this](const objects::ObjectId& id) { return l1_fact(id); });
        final_blow_.set_rule([bt](const objects::ObjectId& id) { return bt->final_blow_player(id); });
        sw_allowed_.set_rule([bt](const int32_t& p) { return static_cast<uint8_t>(bt->special_weapons_allowed(p) ? 1 : 0); });
        bomb_finished_.set_rule([bt](const int32_t& p) { return static_cast<uint8_t>(bt->bombing_run_finished(p) ? 1 : 0); });
        bomb_result_.set_rule([bt](const int32_t& p) { return bt->bombing_run_result(p); });
        retreat_inc_.set_rule([bt](const int32_t& p) { return bt->retreat_increment_frames(p); });
    }
    k.rate_of_damage = [this, vid](objects::ObjectHandle u) { return l1_.get(lane_view(), vid(u)).rate; };
    k.time_till_dead = [this, vid](objects::ObjectHandle u) { return l1_.get(lane_view(), vid(u)).ttd; };
    k.final_blow_player = [this, vid](objects::ObjectHandle o) { return final_blow_.get(lane_view(), vid(o)); };
    k.projectile_types = [this, vid](objects::ObjectHandle u) { return l1_.get(lane_view(), vid(u)).proj; };
    k.current_projectile = [this, vid](objects::ObjectHandle u) { return l1_.get(lane_view(), vid(u)).cur_proj; };
    // aitac t06 [port]: with the AI lane the answer is false (the combat state it reads is not in the lane view)
    k.should_switch_weapons = [this, f = k.should_switch_weapons](objects::ObjectHandle u, objects::ObjectHandle t) {
        return lane_view() ? int32_t{0} : f(u, t);
    };
    k.energy = [this, vid](objects::ObjectHandle u) { return l1_.get(lane_view(), vid(u)).energy; };
    k.in_hero_clash = [this, vid](objects::ObjectHandle u) { return l1_.get(lane_view(), vid(u)).clash != 0; };
    k.hero_clash_locked = [this, vid](objects::ObjectHandle u) { return l1_.get(lane_view(), vid(u)).clash_locked != 0; };
    k.bombing_run_finished = [this](int32_t p) { return bomb_finished_.get(lane_view(), p) != 0; };
    k.bombing_run_result = [this](int32_t p) { return bomb_result_.get(lane_view(), p); };
    // point_in_field / nearest_field read the space fields, fixed at map setup; nearest_field's handle: the snapshot's
    k.nearest_field = [this, f = k.nearest_field](Vec3 p, uint32_t mask) {
        if (!lane_view()) return f(p, mask);
        const objects::ObjectId id = b_->nearest_field(p.x, p.y, mask);
        return id == objects::kNoObjectId ? objects::ObjectHandle{} : world_->view_store().find(id);
    };
    k.object_in_field = [this, vid, f = k.object_in_field](objects::ObjectHandle o, uint32_t kind) {
        if (!lane_view()) return f(o, kind);  // the battle's answer for every kind (l1_ holds the space fields only)
        const int i = kind == 1u ? 0 : kind == 2u ? 1 : kind == 4u ? 2 : kind == 8u ? 3 : -1;
        return i >= 0 ? static_cast<int32_t>(l1_.get(true, vid(o)).field[i]) : -1;
    };
    k.build_pad_contents = [this, vid, f = k.build_pad_contents](objects::ObjectHandle pad) {
        if (!lane_view()) return f(pad);
        const objects::ObjectId id = vid(pad);
        for (const LaneView::Pad& p : view_.pads)
            if (p.pad == id) return p.contents == objects::kNoObjectId ? objects::ObjectHandle{} : world_->view_store().find(p.contents);
        return objects::ObjectHandle{};
    };
    k.weapon_readiness = [this, vid, f = k.weapon_readiness](objects::ObjectHandle w) {
        return lane_view() && view_.sw ? view_.sw->readiness(vid(w), view_.frame) : f(w);
    };
    k.tsw_state = [this, vid, f = k.tsw_state](objects::ObjectHandle t) { return lane_view() && view_.sw ? view_.sw->tsw_state(vid(t)) : f(t); };
    k.special_weapons_allowed = [this](int32_t p) { return sw_allowed_.get(lane_view(), p) != 0; };
    k.engines_online = [this, vid](objects::ObjectHandle u) { return l1_.get(lane_view(), vid(u)).engines; };
    k.retreat_increment_frames = [this](int32_t p) { return retreat_inc_.get(lane_view(), p); };
    // ---- writes: queued (host ops), the same-call answer predicted from the view ----
    host_writes_.bind(HostOp::Divert, k.move_to, [this, vid, owner_of](auto queue, objects::ObjectHandle u, Vec3 p) {
        const objects::ObjectId id = vid(u);
        const LaneView::Unit* v = view_unit(id);
        if (!v || !v->live || !v->movable) return false;
        queue({.owner = owner_of(id), .p = p, .ids = {id}});
        // One per unit: the scripts see the unit as locked until divert_applied's report is delivered.
        world_->object_bridge().remaining_state(id).diversion = lua::Diversion::Pending;
        return true;
    }, [this](auto& live, const lua::LaneWrite& w, objects::ObjectHandle h, const objects::ObjectStore&) {
        const objects::ObjectId id = w.ids.empty() ? objects::kNoObjectId : w.ids.front();
        // The live move answers true for a locked unit, which keeps its order.
        Vec3 goal{};
        const bool moving = !b_->movement_locked(id) && live(h, w.p) && script_hooks_.move_goal(h, goal);
        divert_applied(id, moving, goal);
    });
    host_writes_.bind(HostOp::Build, k.build, [this, vid, owner_of](auto queue, objects::ObjectHandle pad, objects::TypeIndex t, bool check) {
        const objects::ObjectId id = vid(pad);
        queue({.on = check, .owner = owner_of(id), .value = static_cast<int32_t>(t), .ids = {id}});
        for (const LaneView::Pad& p : view_.pads)
            if (p.pad == id) return p.contents == objects::kNoObjectId ? 1 : 0;
        return 0;
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle h, const objects::ObjectStore&) {
        live(h, static_cast<objects::TypeIndex>(w.value), w.on != 0);
    });
    host_writes_.bind(HostOp::LockPad, k.lock_build_pad, [vid, owner_of](auto queue, objects::ObjectHandle pad, bool lock) {
        const auto id = vid(pad);
        queue({.on = lock, .owner = owner_of(id), .ids = {id}});
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle h, const objects::ObjectStore&) {
        live(h, w.on != 0);
    });
    host_writes_.bind_strikes(k);
    host_writes_.bind_environment(k);
    host_writes_.bind(HostOp::ReleaseClash, k.release_hero_clash_lock, [this, vid, owner_of](auto queue, objects::ObjectHandle u) {
        const objects::ObjectId id = vid(u);
        queue({.owner = owner_of(id), .ids = {id}});
        return l1_.get(true, id).clash_locked != 0;
    }, [](auto& live, const lua::LaneWrite&, objects::ObjectHandle h, const objects::ObjectStore&) {
        live(h);
    });
    host_writes_.bind(HostOp::SwBegin, k.begin_targeting, [this, vid, owner_of](auto queue, objects::ObjectHandle w) {
        const objects::ObjectId id = vid(w);
        queue({.owner = owner_of(id), .ids = {id}});
        return view_.sw->begin_targeting(id, view_.frame);  // the copy's dry run (it also answers the next reads)
    }, [](auto& live, const lua::LaneWrite&, objects::ObjectHandle h, const objects::ObjectStore&) {
        live(h);
    }, [this] { return view_.sw.has_value(); });
    host_writes_.bind(HostOp::SwFire, k.fire_at_object, [this, vid, owner_of](auto queue, objects::ObjectHandle w, objects::ObjectHandle t) {
        const objects::ObjectId id = vid(w), tid = vid(t);
        queue({.owner = owner_of(id), .target = tid, .ids = {id}});
        return !view_.finished && tid != objects::kNoObjectId && tid != id && view_.sw->readiness(id, view_.frame) >= 1.0f;
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle h, const objects::ObjectStore& st) {
        live(h, w.target == objects::kNoObjectId ? objects::ObjectHandle{} : st.find(w.target));
    }, [this] { return view_.sw.has_value(); });
    host_writes_.bind(HostOp::SwLob, k.fire_lobbing_at, [this, vid, owner_of](auto queue, objects::ObjectHandle w, Vec3 p) {
        const objects::ObjectId id = vid(w);
        queue({.owner = owner_of(id), .p = p, .ids = {id}});
        return !view_.finished && (view_.sw->kinds(id) & tactical::abilities::kSwLobbing) != 0 && owner_of(id) >= 0;
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle h, const objects::ObjectStore&) {
        live(h, w.p);
    }, [this] { return view_.sw.has_value(); });
    host_writes_.bind(HostOp::TswFire, k.tsw_fire, [this, vid, owner_of](auto queue, objects::ObjectHandle t) {
        const objects::ObjectId id = vid(t);
        queue({.owner = owner_of(id), .ids = {id}});
        return view_.sw->tsw_fire(id, view_.tsw_planet_ok, view_.frame);  // dry run on the copy
    }, [](auto& live, const lua::LaneWrite&, objects::ObjectHandle h, const objects::ObjectStore&) {
        live(h);
    }, [this] { return view_.sw.has_value(); });
    host_writes_.bind_movement(k, [this]() -> const objects::ObjectStore& { return world_->view_store(); });
    // #636: Are_On_Opposite_Sides_Of_Shield from the capture's shields
    k.opposite_sides_of_shield = [this, f = k.opposite_sides_of_shield](Vec3 a, Vec3 b, int32_t player) {
        if (!lane_view()) return f(a, b, player);
        return view_opposite_sides_of_shield(a, b, -1, true);
    };
    k.opposite_sides_of_shield4 = [this, f = k.opposite_sides_of_shield4](Vec3 a, Vec3 b, int32_t player, bool friendly) {
        if (!lane_view()) return f(a, b, player, friendly);
        return view_opposite_sides_of_shield(a, b, player, friendly);
    };
    host_writes_.bind(HostOp::HyperspaceOut, k.hyperspace_out_link, [this, vid, owner_of](auto queue, objects::ObjectHandle u, int32_t delay, bool keep) {
        const objects::ObjectId id = vid(u);
        queue({.on = keep, .owner = owner_of(id), .value = delay, .ids = {id}});
        const LaneView::Unit* v = view_unit(id);
        return v && v->live;
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle h, const objects::ObjectStore&) {
        live(h, w.value, w.on != 0);
    });
    // slice 4e (part 3): the fogged test from the capture; Reveal_All / Temporary_Reveal / Disable_Rendering queued
    fog_hooks_.object_hidden = [this, vid, f = fog_hooks_.object_hidden](objects::ObjectHandle o, int32_t player, bool force) {
        if (!lane_view()) return f ? f(o, player, force) : false;
        const auto pk = std::find(view_.fog_players.begin(), view_.fog_players.end(), player);
        if (pk == view_.fog_players.end()) return false;
        const objects::ObjectId id = vid(o);
        const auto& v = view_.fog_hidden;
        const auto it = std::lower_bound(v.begin(), v.end(), id, [](const std::pair<objects::ObjectId, uint32_t>& a, objects::ObjectId x) { return a.first < x; });
        if (!force) return false;  // [port] not captured: the bindings ask with force = 1 only (Find_Nearest)
        const auto bit = static_cast<uint32_t>(pk - view_.fog_players.begin());
        return it != v.end() && it->first == id && ((it->second >> bit) & 1u) != 0;
    };
    // #636: the bindings take the lane_write path before they ask for an object's fog view (never reached on the lane)
    fog_hooks_.object = [this, f = fog_hooks_.object](objects::ObjectHandle o, tactical::fog::FogObject& out) {
        if (!lane_view()) return f ? f(o, out) : false;
        lane_live_read("fog_object");
        return false;
    };
    // #816: Fire_Special_Weapon on a space station - the readiness and the can-fire test from the capture, the order queued.
    k.station_readiness = [this, vid, f = k.station_readiness](objects::ObjectHandle h) {
        if (!lane_view()) return f(h);
        const LaneView::Station* v = view_station(vid(h));
        return v ? v->readiness : -1.0f;
    };
    host_writes_.bind(HostOp::StationFire, k.station_fire, [this, vid, owner_of](auto queue, objects::ObjectHandle h, objects::ObjectHandle t, int32_t player) {
        const objects::ObjectId id = vid(h), tid = vid(t);
        queue({.owner = owner_of(id), .value = player, .target = tid, .ids = {id}});
        const LaneView::Station* v = view_station(id);
        return v && std::binary_search(v->can_fire.begin(), v->can_fire.end(), tid);
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle h, const objects::ObjectStore& st) {
        live(h, w.target == objects::kNoObjectId ? objects::ObjectHandle{} : st.find(w.target), w.value);
    });
    // #816: Get_Bribe_Cost's battle planet, as captured
    k.battle_planet_corruption = [this, f = k.battle_planet_corruption]() { return lane_view() ? view_.planet_corruption : f(); };
    // #634: Set_Garrison_Spawn / Prevent_Opportunity_Fire of the AI VMs (the bridge's switches) are batch writes too.
    lua::ObjectBridge& br = world_->object_bridge();
    // #816: garrison containment (Is_In_Garrison, Has_Garrison, Get_Garrisoned_Units, Get_Parent_Object, ...) from the
    // captured garrisons; other objects keep the snapshot store's container links, as the live hooks keep the battle store's.
    br.container_of = [this, f = br.container_of](objects::ObjectHandle o) {
        if (!lane_view()) return f(o);
        const objects::ObjectStore& vs = world_->view_store();
        if (!vs.exists(o)) return objects::ObjectHandle{};
        const objects::ObjectId holder = view_garrison_holder(vs.id(o));
        return holder != objects::kNoObjectId ? vs.find(holder) : vs.container(o);
    };
    br.contents_of = [this, f = br.contents_of](objects::ObjectHandle o) {
        if (!lane_view()) return f(o);
        std::vector<objects::ObjectHandle> res;
        const objects::ObjectStore& vs = world_->view_store();
        if (!vs.exists(o)) return res;
        const objects::ObjectId id = vs.id(o);
        const auto it = std::lower_bound(view_.garrisons.begin(), view_.garrisons.end(), id,
                                         [](const LaneView::Garrison& g, objects::ObjectId k) { return g.holder < k; });
        if (it != view_.garrisons.end() && it->holder == id)
            for (const objects::ObjectId m : it->occupants) res.push_back(vs.find(m));
        if (!res.empty()) return res;
        for (const objects::ObjectHandle m : vs.all_objects())
            if (vs.container(m) == o) res.push_back(m);
        return res;
    };
}

void BattleAi::capture_pads() {
    view_.pads.clear();
    for (const TacticalBattle::PadState& p : b_->pads())
        view_.pads.push_back({p.pad, p.built != objects::kNoObjectId ? p.built : p.uc, p.cooldown_end});
}

// #816: what the AI VMs' garrison, space-station and bribe-planet hooks read with the lane on.
void BattleAi::capture_script_reads() {
    // the garrisons: every holder with a battle unit inside, its occupants in entry order
    view_.garrisons.clear();
    view_.garrisoned.clear();
    {
        std::vector<objects::ObjectId> holders;
        for (const TacticalBattle::Unit& u : b_->units())
            if (const objects::ObjectId h = b_->garrison_holder_of(u.id); h != objects::kNoObjectId) holders.push_back(h);
        std::sort(holders.begin(), holders.end());
        holders.erase(std::unique(holders.begin(), holders.end()), holders.end());
        for (const objects::ObjectId h : holders) {
            view_.garrisons.push_back({h, b_->garrisoned_units(h)});
            for (const objects::ObjectId m : view_.garrisons.back().occupants) view_.garrisoned.emplace_back(m, h);
        }
        std::sort(view_.garrisoned.begin(), view_.garrisoned.end());
    }
    // the space stations' special-weapon hard points and the combat units each can fire at (space only: a land battle has
    // no star base)
    view_.stations.clear();
    if (b_->is_space()) {
        const tactical::combat::CombatSystem& cs = b_->combat();
        std::vector<objects::ObjectId> ids;
        for (size_t i = 0; i < cs.unit_count(); ++i) ids.push_back(cs.unit_id_at(i));
        std::sort(ids.begin(), ids.end());
        for (const objects::ObjectId id : ids) {
            const float r = cs.special_weapon_readiness(id);
            if (r < 0.0f) continue;
            LaneView::Station st;
            st.id = id;
            st.readiness = r;
            for (const objects::ObjectId t : ids)
                if (cs.special_weapon_can_fire(id, t)) st.can_fire.push_back(t);
            view_.stations.push_back(std::move(st));
        }
    }
    view_.planet_corruption = battle_planet_corruption_live();
}

const BattleAi::LaneView::Station* BattleAi::view_station(objects::ObjectId id) const {
    const auto it = std::lower_bound(view_.stations.begin(), view_.stations.end(), id,
                                     [](const LaneView::Station& s, objects::ObjectId k) { return s.id < k; });
    return it != view_.stations.end() && it->id == id ? &*it : nullptr;
}

// the l1_ rule - one battle unit or container's L1 answers (const battle reads: the capture runs it in parallel).
BattleAi::L1Fact BattleAi::l1_fact(objects::ObjectId id) const {
    const TacticalBattle* bt = b_;
    L1Fact o;
    o.rate = bt->rate_of_damage(id);
    o.ttd = bt->time_till_dead(id);
    o.cur_proj = bt->current_projectile(id);
    o.engines = bt->engines_online(id);
    o.energy = bt->combat().has_unit(id) ? bt->combat().energy(id) : -1.0f;
    o.clash = bt->combat().has_unit(id) && (bt->combat().flags(id) & tactical::combat::kUnitHeroClash) != 0 ? 1 : 0;
    o.clash_locked = bt->hero_clash_locked(id) ? 1 : 0;
    if (bt->is_space())
        for (int k = 0; k < 4; ++k) o.field[k] = static_cast<int8_t>(bt->object_in_field(id, 1u << k));
    o.proj = bt->projectile_types(id);
    return o;
}

void BattleAi::capture_l1() {
    ALAMO_PROFILE_SCOPE("tac.cap.l1");  // wall clock only
    LaneView& v = view_;
    std::vector<objects::ObjectId> ids;
    for (const TacticalBattle::Unit& u : b_->units()) ids.push_back(u.id);
    for (const TacticalBattle::Container& c : b_->containers()) ids.push_back(c.id);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    // slice 4f: the l1_ rule per object in parallel (const battle reads, per-index outputs); as fact tables
    l1_.capture(std::move(ids), host_->parallel_for(), 16);
    {
        std::vector<objects::ObjectId> blows;
        for (const auto& [id, player] : b_->final_blows()) blows.push_back(id);
        final_blow_.capture(std::move(blows));
    }
    {
        std::vector<int32_t> all(static_cast<size_t>(host_->players()));
        for (size_t p = 0; p < all.size(); ++p) all[p] = static_cast<int32_t>(p);
        sw_allowed_.capture(all);
        host_writes_.capture_strikes(all);
        bomb_finished_.capture(all);
        bomb_result_.capture(all);
        retreat_inc_.capture(all);
    }
    v.sw = b_->special_weapons();
    const TacticalBattle* bt = b_;
    ALAMO_PROFILE_SCOPE("tac.cap.fog");  // wall clock only
    // slice 4e (part 3): the AI players' fogged test of every object (force 1)
    v.fog_players.clear();
    v.fog_hidden.clear();
    if (b_->fog()) {
        for (size_t p = 0; p < ai_side_.size(); ++p)
            if (ai_side_[p]) v.fog_players.push_back(static_cast<int32_t>(p));
        const objects::ObjectStore& st = mode_->primary();
        std::vector<objects::ObjectId> fids;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h)) fids.push_back(st.id(h));
        std::vector<uint32_t> bits(fids.size(), 0);  // slice 4f: in parallel, per-index outputs
        host_->parallel_for()(static_cast<uint32_t>(fids.size()), 64, [&](uint32_t begin, uint32_t end) {
            for (uint32_t i = begin; i < end; ++i)
                for (size_t k = 0; k < v.fog_players.size(); ++k)
                    if (bt->fog_object_hidden(v.fog_players[k], fids[i], true)) bits[i] |= 1u << k;  // the bindings: force only
        });
        for (size_t i = 0; i < fids.size(); ++i)
            if (bits[i]) v.fog_hidden.emplace_back(fids[i], bits[i]);
        std::sort(v.fog_hidden.begin(), v.fog_hidden.end());
    }
    // slice 4f: the perception's point test (FogOfWar::point_fogged with force 1) on copies of the AI players' grids
    ALAMO_PROFILE_SCOPE("tac.cap.fog_grids");  // wall clock only
    const tactical::fog::FogOfWar* fog = b_->fog();
    v.fog_live = fog && fog->started() && fog->fow_active();
    v.fog_grids.resize(v.fog_live ? v.fog_players.size() : 0);  // copied into the kept buffers
    if (fog)  // #21: fog_grids is empty without fog, which the analyzer can't see
        for (size_t k = 0; k < v.fog_grids.size(); ++k) {
            const tactical::fog::FogGrid* g = fog->grid(v.fog_players[k]);
            if (g) v.fog_grids[k] = *g;
            else v.fog_grids[k] = tactical::fog::FogGrid{};
        }
    // TacticalBattle::tsw_fire's planet gate (0x42a720)
    v.tsw_planet_ok = false;
    const auto planet = b_->request().info.planet;
    if (!b_->finished() && !b_->tsw_planet_destroyed() && planet < b_->galaxy()->planets().size() && !b_->galaxy()->planets()[planet].destroyed) {
        const uint32_t gt = b_->galaxy()->planets()[planet].type;
        if (gt < b_->galaxy()->rules().types.size()) {
            const objects::TypeIndex t = b_->catalog()->types().resolve_name(b_->galaxy()->rules().types[gt].name);
            v.tsw_planet_ok = t != objects::kNone && b_->catalog()->types().get(t, objects::tags::Planet_Is_Destroyable_By_TSW);
        }
    }
}

// These bridge and fog effects may also arrive in a restored batch.
void BattleAi::bind_lane_effects() {
    const auto store = [this]() -> const objects::ObjectStore& { return world_->view_store(); };
    auto writer = host_writes_.bind_fog(store,
        [this](const lua::LaneWrite& w, auto, const auto&) {
            if (auto* fog = b_->fog_rw()) fog->reveal_all(w.owner);
        },
        [this](const lua::LaneWrite& w, auto, const auto&) {
            if (auto* fog = b_->fog_rw()) {
                tactical::fog::FogObject o;
                const auto id = w.ids.empty() ? objects::kNoObjectId : w.ids.front();
                if (b_->fog_object(id, o)) fog->temporary_reveal(w.owner, o, w.seconds);
            }
        },
        [this](const lua::LaneWrite& w, auto, const auto&) {
            if (auto* fog = b_->fog_rw()) fog->disable_rendering(w.seconds != 0.0f);
        });
    if (world_->ai_lane()) fog_hooks_.lane_write = std::move(writer);
    auto* br = world_->ai_lane() ? &world_->object_bridge() : nullptr;
    host_writes_.bind_switch(HostOp::GarrisonSpawn, br ? &br->garrison_spawn_changed : nullptr, store,
        [this](const lua::LaneWrite& w, auto h, const auto& st) {
            if (st.alive(h)) b_->set_garrison_spawn(st.id(h), w.on != 0);
        });
    host_writes_.bind_switch(HostOp::OpportunityFire, br ? &br->opportunity_fire_changed : nullptr, store,
        [this](const lua::LaneWrite& w, auto h, const auto& st) {
            if (st.alive(h)) b_->script_opportunity_fire(st.id(h), w.on != 0);
        });
}

}  // namespace alamo::sim
