// #882: the battle's hangar glue that writes battle state, over a BattleHangarWriteHost (battle_hangar_works.hpp). Moved
// from tactical_battle_hangar.cpp (hg_production, hg_production_command, hg_station_upgrade, hg_raise_tech, hg_refund,
// hg_forget, hg_unit_removed, hg_remove_silently); the steps and their order are unchanged.
#include "alamo/sim/battle_hangar_works.hpp"

#include <algorithm>
#include <cstddef>
#include <string_view>

#include "alamo/core/ascii.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/tactical/hangar/contents.hpp"
#include "alamo/tactical/hangar/engine_loops.hpp"
#include "alamo/tactical/hangar/hangar_system.hpp"

namespace alamo::sim {

namespace th = alamo::tactical::hangar;

namespace {
objects::BehaviorTypeId dummy_upgrade_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("DUMMY_UPGRADE");
    return id;
}
}  // namespace

void BattleHangarWorks::refund(uint32_t order, float done) {
    for (const BattleHangarState::OrderCost& c : s_->order_cost)
        if (c.order == order) {
            // #222 (legacy docs/re/BKG1_RE_ANSWERS.md §7.3 [H]): cancel 0x498820 refunds 0x499000(entry), the full price for
            // a payer charged up front (a FoC human) and clamp(1 - remaining / total, 0, 1) x price for one that is not
            // (0x289050 true: every AI player, whose plan escrow paid), through Add_Credits with the AI notify on
            // (legacy docs/re/A2K_T10_CREDIT_NOTIFY_RE.md Q3).
            const float refund = c.ai ? std::clamp(done, 0.0f, 1.0f) * c.cost : c.cost;
            if (refund > 0.0f) host_->refund_credits(c.player, refund);
            break;
        }
    forget(order);
}

void BattleHangarWorks::forget(uint32_t order) {
    std::vector<BattleHangarState::OrderCost>& v = s_->order_cost;
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].order == order) {
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
}

commands::RejectReason BattleHangarWorks::production_command(const objects::ObjectStore& st, int32_t p, const ProductionOrder& ev,
                                                             bool ai) {
    using R = commands::RejectReason;
    th::TacticalProduction* const production = sys_.production;
    if (!production) return R::Unhandled;
    const objects::GameObjectTypes& types = host_->types();
    const uint32_t loc = ev.location;
    if (loc == commands::kNoObject || loc > 0x7FFFFFFFu) return R::InvalidTarget;
    const auto builder = static_cast<objects::ObjectId>(loc);
    if (ev.cancel) {
        // The index-th order of the player at this builder (queue order).
        uint32_t k = 0;
        const uint32_t want = ev.index;
        for (const th::BuildOrder& o : production->queue(p)) {
            if (o.builder != builder) continue;
            if (k++ != want) continue;
            const uint32_t id = o.id;
            const float done = o.built_fraction();
            host_->present(PresentationEventKind::ProductionCanceled, p, builder, o.type, id);  // ref2 t02 (before cancel drops o)
            production->cancel(id);
            refund(id, done);
            s_->prod_used = s_->used = true;
            return R::None;
        }
        return R::InvalidTarget;
    }
    const auto type = static_cast<objects::TypeIndex>(ev.type);
    const BattleHangarGlue rules(*host_);
    if (!rules.buildable(st, p, builder, type)) return R::NotAllowed;
    if (rules.queue_full(p, type)) return R::NotAllowed;  // a human's queue holds Max_Build_Queue entries
    // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §7.3 item 3): enqueue 0x496a20 tests and takes the full cost only when 0x289050
    // is false (a FoC human); an AI player's entry is not charged here: its plan paid the price at accept into an escrow
    // that this accepted enqueue draws down (tactical_ai.cpp). The entry still keeps the price, for the cancel refund (#222).
    const auto cost = static_cast<float>(host_->tactical_price(type));  // #660: 0x496d80's base price 0x3743f0 (campaign: _Campaign)
    if (!ai && cost > 0.0f) {
        const float have = host_->credits(p);
        if (have < cost) return R::CannotAfford;
        host_->add_credits(p, -cost);
    }
    // 0x496f00: Tactical_Build_Time_Seconds x the AI difficulty multiplier for a non-human AI player (Space_ /
    // Land_Build_Time_Multiplier, set by BattleAi), in the order of SKIRMISH_SETUP §3 [H]: seconds x GC
    // Tactical_Build_Time_Multiplier (shipped 1.0) x the AI multiplier. [port] The build-time modifiers (list 10)
    // are not applied. mcx4 t07 (Q7.2): in a campaign battle the faction's
    // Corruption_Tactical_Production_Time_Multipliers entry (planet corrupted ? 1 : 0) multiplies the time (#660: reached by
    // a campaign battle's production; a skirmish has no factor). [port] Corruption_Tactical_Production_Price_Multipliers is not
    // applied (FoC ships 1.0, 1.0: parity tier 1, the same price). 0x496d80's own price factor applies only
    // while a tactical price modifier is active for the type; the port has no such modifier map, so it is not applied.
    float seconds = static_cast<float>(types.get(type, objects::tags::Tactical_Build_Time_Seconds));  // int field
    seconds = seconds * host_->build_time_multiplier();
    float factor = 1.0f;
    if (host_->ai_build_time_multiplier(p, factor)) seconds *= factor;
    if (host_->corruption_time_factor(p, factor)) seconds *= factor;
    const uint32_t id = production->enqueue(p, builder, static_cast<int32_t>(type), seconds, host_->frame(), static_cast<uint8_t>(rules.queue_of(type)));
    s_->order_cost.push_back(BattleHangarState::OrderCost{id, p, cost, ai});
    host_->present(PresentationEventKind::ProductionBegin, p, builder, static_cast<int32_t>(type), id);  // ref2 t02
    s_->prod_used = s_->used = true;
    return R::None;
}

void BattleHangarWorks::remove_silently(objects::ObjectId id, const objects::ObjectStore& st) {
    if (sys_.contents && sys_.contents->remove(id)) s_->prod_used = true;
    BattleHangarWriteHost::UnitRef u;
    if (host_->find_unit(id, u)) return;  // battle units: the battle's silent kill does the rest
    host_->forget_ability_object(id);
    std::vector<BattleHangarState::UpgradeObject>& v = s_->upgrade_objs;
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].id == id) {
            // #459 (0x379df0 -> 0x4bb690): an upgrade object that loses its container leaves the planet's records.
            host_->track_upgrade(false, v[i].h, st);
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
            s_->prod_used = true;
            break;
        }
}

void BattleHangarWorks::unit_removed(objects::ObjectId id) {
    if (sys_.loops) sys_.loops->remove(id);
    if (sys_.contents) {
        // Any removal leaves its container; a container's contents go with it (removed next frame [port: the original's
        // eject / kill policy for station contents is not specified]) and its build orders are refunded.
        if (sys_.contents->remove(id)) s_->prod_used = true;
        for (const objects::ObjectId o : sys_.contents->remove_container(id)) {
            s_->orphans.push_back(o);
            s_->prod_used = true;
        }
    }
    if (sys_.production)
        for (const th::BuildOrder& o : sys_.production->builder_removed(id)) {
            refund(o.id, o.built_fraction());
            s_->prod_used = true;
        }
    th::HangarSystem* const hangars = sys_.hangars;
    if (!hangars) return;
    if (hangars->has_carrier(id)) hangars->remove_carrier(id);
    if (hangars->carrier_of(id) != tactical::combat::kNoObject) hangars->squadron_removed(id, host_->frame());
}

void BattleHangarWorks::production(objects::ObjectStore& store, SimRng& rng) {
    // Contents of containers removed last frame: removed silently [port].
    if (!s_->orphans.empty()) {
        const std::vector<objects::ObjectId> orphans = std::move(s_->orphans);
        s_->orphans.clear();
        for (const objects::ObjectId id : orphans) {
            // mcx4 t04 (REMAINING_GAPS §1.4 callers, kill path 0x391310 [H]; STATION_HANGARS_SOUND §2.9: Kill kills the
            // contents list): in a skirmish an object with Tactical_Destruction_Decrements_Tech_Level that dies lowers its
            // owner's tech level by 1 (the owner only, no ally sweep). [M] the orphaned contents of a dead container count
            // as killed. ledger: consumes GameObjectType.Tactical_Destruction_Decrements_Tech_Level
            if (host_->skirmish_options().skirmish) {
                const objects::ObjectHandle oh = store.find(id);
                if (store.alive(oh) && host_->types().get(store.type(oh), objects::tags::Tactical_Destruction_Decrements_Tech_Level)) {
                    const int32_t ow = store.owner(oh);
                    if (ow >= 0 && static_cast<size_t>(ow) < s_->tech_bonus.size()) --s_->tech_bonus[static_cast<size_t>(ow)];
                }
            }
            remove_silently(id, store);
            host_->kill_silently(store.find(id));
        }
    }
    th::TacticalProduction* const production = sys_.production;
    if (!production) return;
    const objects::GameObjectTypes& types = host_->types();
    production->update(host_->frame());
    const std::vector<th::BuildOrder> done(production->completed().begin(), production->completed().end());
    production->clear_completed();
    for (const th::BuildOrder& o : done) {
        s_->prod_used = s_->used = true;
        forget(o.id);
        BattleHangarWriteHost::UnitRef b;
        if (!host_->find_unit(o.builder, b) || !b.live || !store.alive(b.h) || o.type < 0) continue;  // builder gone: dropped
        host_->present(PresentationEventKind::ProductionCompleted, o.player, o.builder, o.type, o.id);  // ref2 t02
        const auto t = static_cast<objects::TypeIndex>(o.type);
        const Vec3 pos = store.position(b.h), facing = store.facing(b.h);
        if (dummy_upgrade_behavior() != objects::kNoBehavior && types.has_behavior(t, objects::BehaviorSet::Union, dummy_upgrade_behavior())) {
            // DUMMY_UPGRADE: an object of the player in the builder's contents (no combat unit); its Skirmish_Automatic
            // ability (e.g. Starbase_Upgrade_Ability) is scheduled by add_container.
            objects::SpawnParams sp;
            sp.type = t;
            sp.owner = o.player;
            sp.position = pos;
            sp.facing = facing;
            const objects::ObjectHandle h = store.create(sp);
            if (!store.alive(h)) continue;
            const objects::ObjectId id = store.id(h);
            sys_.contents->add(o.builder, id);
            host_->add_upgrade_abilities(id, t, o.player, rng);
            s_->upgrade_objs.push_back(BattleHangarState::UpgradeObject{id, h});
            host_->track_upgrade(true, h, store);  // #459 (0x498170 -> 0x4b7090): the planet's persistent upgrade objects
            // s78n t20 fix (SKIRMISH_SETUP §3 "Completion (0x498f70)": signal 0x22 is raised for every finished build,
            // before the DUMMY_UPGRADE branch; AI_GALACTIC_3 §1.11: the AI build task waits for it): the upgrade's
            // completion is reported too (no pool entry). Without it a land task force whose to-produce list holds an
            // upgrade never finished Produce_Force - Tactical_Multiplayer_Build_Land_Units_Generic (not removable by
            // the goal system) then held its plan for the rest of the battle and its player built no more units.
            // [port] land only: in space the AI claims the new object of the type (claim_produced).
            if (!host_->space()) host_->production_done(o.player, static_cast<uint32_t>(t), false);
        } else if (!host_->space()) {
            // q6 t19 (SKIRMISH_SETUP §3 / §3.1 item 1): a finished land build never spawns. 0x27fad0 appends the type to
            // the player's reinforcement pool; the human / AI Reinforce drops it later through its landing object
            // (Company_Transport_Unit, A1_READINGS §35). Signal 0x22 (production_done) tells the AI build task.
            host_->production_done(o.player, static_cast<uint32_t>(t), true);
        } else {
            // Space: the normal tactical spawn at the builder [port: SKIRMISH_SETUP §3 puts space builds in the pool too;
            // no initial order].
            host_->spawn_built(o.type, o.player, pos, facing, rng);
        }
        // mcx4 t04 (build service 0x498170 [H], REMAINING_GAPS §1.4): a finished build of a type with
        // Tactical_Build_Increments_Tech_Level sets every player allied with the builder's owner (itself included) that
        // has the same faction to the owner's tech level + 1 (FoC: the skirmish EC_ / RC_ / UC_Level_*_Tech_Upgrade).
        if (types.get(t, objects::tags::Tactical_Build_Increments_Tech_Level)) raise_tech(o.player);
    }
}

void BattleHangarWorks::raise_tech(int32_t player) {
    std::vector<int32_t>& bonus = s_->tech_bonus;
    const size_t players = host_->player_count();
    if (player < 0 || static_cast<size_t>(player) >= bonus.size() || static_cast<size_t>(player) >= players) return;
    const int32_t next = BattleHangarGlue(*host_).tech(player) + 1;
    const uint32_t faction = host_->faction(player);
    for (size_t p = 0; p < bonus.size() && p < players; ++p) {
        const auto pi = static_cast<int32_t>(p);
        if (pi != player && !host_->friendly(player, pi)) continue;  // 0x2823e0: allied (itself included)
        if (host_->faction(pi) != faction) continue;
        bonus[p] = next - host_->galactic_tech_level(pi);
    }
    s_->prod_used = true;
}

void BattleHangarWorks::station_upgrade(objects::ObjectStore& store, objects::ObjectId source, objects::ObjectId target) {
    // legacy docs/re/STATION_HANGARS_SOUND.md §1.2 steps 2-11 (host order, ability SpawnPurpose::StationUpgrade).
    const objects::GameObjectTypes& types = host_->types();
    BattleHangarWriteHost::UnitRef s;
    if (!host_->find_unit(source, s) || !s.live || !store.alive(s.h)) return;
    const objects::TypeIndex next =
        types.resolve_name(ascii_trim(types.get(static_cast<objects::TypeIndex>(s.type), objects::tags::Next_Level_Base)));
    if (next == objects::kNone || next >= types.size()) return;  // top level: no upgrade
    const objects::ObjectHandle sh = s.h;
    const int32_t owner = store.owner(sh);
    const Vec3 pos = store.position(sh), facing = store.facing(sh);
    // 3. S' for S's owner at S's position / facing: its own creation draws (hardpoints, SAP init, hangar first-due).
    const objects::ObjectId sid = source;
    const objects::ObjectId nid = host_->spawn_unit(static_cast<int32_t>(next), pos, facing, owner);
    if (nid == objects::kNoObjectId) return;
    // 4, 9, 10 (hangar part): hardpoint copy by index, spawn flag, S dropped from the hangar.
    host_->complete_station_upgrade(sid, nid);
    // 5. contents S -> S' (list order; the upgrade object itself moves with them).
    if (sys_.contents && sys_.contents->move_all(sid, nid) > 0) s_->prod_used = true;
    // 7-8. tech +1 for the upgrade object's owner, then every ally in player order [port: battle-local bonus]; each
    // bumped player's build orders at S continue at S' (progress kept).
    const objects::ObjectHandle uh = store.find(target);
    const int32_t o = store.alive(uh) ? store.owner(uh) : owner;
    std::vector<int32_t>& bonus = s_->tech_bonus;
    auto bump = [&](int32_t p) {
        ++bonus[static_cast<size_t>(p)];
        if (sys_.production && sys_.production->retarget(p, sid, nid) > 0) s_->prod_used = true;
    };
    if (o >= 0 && static_cast<size_t>(o) < bonus.size()) {
        bump(o);
        for (size_t p = 0; p < bonus.size(); ++p)
            if (static_cast<int32_t>(p) != o && host_->friendly(o, static_cast<int32_t>(p))) bump(static_cast<int32_t>(p));
    }
    // 6 / 11: the host copies selection and control groups and plays the announcement (station_upgrades()).
    s_->upgrades.push_back(BattleHangarState::StationUpgrade{sid, nid, o});
    // 10. S removed silently (no death clone, explosion or survivors); its contents list is empty after the move.
    if (sys_.contents)
        for (const objects::ObjectId left : sys_.contents->remove_container(sid)) s_->orphans.push_back(left);
    BattleHangarWriteHost::UnitRef again;
    if (host_->find_unit(sid, again)) host_->kill_silently(again.h);
    s_->used = true;
}

}  // namespace alamo::sim
