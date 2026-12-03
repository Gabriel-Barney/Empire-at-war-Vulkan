// #882: the battle's hangar glue that writes battle state, over a BattleHangarWriteHost (battle_hangar_works.hpp). Moved
// from tactical_battle_hangar.cpp (hg_production, hg_production_command, hg_station_upgrade, hg_raise_tech, hg_refund,
// hg_forget, hg_unit_removed, hg_remove_silently; part 2: hg_tick, hg_spawn, hg_land_launch, hg_squadron_members,
// hg_adopt, hg_engine_service, hg_holster_*, saber_throw_service); the steps and their order are unchanged.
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
#include "alamo/tactical/services/stream_rng.hpp"  // counter-based streams

namespace alamo::sim {

namespace th = alamo::tactical::hangar;

namespace {
Vec3 sv(tactical::Vec3 v) { return Vec3{v.x, v.y, v.z}; }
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
            std::vector<objects::ObjectId> ordered;
            (void)spawn(store, o.type, o.player, pos, facing, pos, false, rng, ordered);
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

// ---- part 2: launches and spawns, adoption, engine loops, holsters, Saber_Throw ----

bool BattleHangarWorks::squadron_members(const objects::GameObjectTypes& types, int32_t type, std::vector<int32_t>& members) {
    members.clear();
    if (type < 0 || static_cast<size_t>(type) >= types.size()) return false;
    for (const std::string_view n : types.get(static_cast<objects::TypeIndex>(type), objects::tags::Squadron_Units)) {
        const objects::TypeIndex m = types.resolve_name(ascii_trim(n));
        if (m != objects::kNone) members.push_back(static_cast<int32_t>(m));
    }
    return !members.empty();
}

objects::ObjectId BattleHangarWorks::spawn(objects::ObjectStore& store, int32_t type, int32_t owner, Vec3 origin, Vec3 facing, Vec3 ring_center,
                                           bool launched, SimRng& rng, std::vector<objects::ObjectId>& ordered, bool space_launch) {
    // A launched / produced unit: a squadron (company members at `origin` with `facing`, ids ascending, then its team
    // container) or a single ship on the first free ring spot around `ring_center`. Returns the object the hangar binds
    // (team container, else the first member / the ship); `ordered` gets the movable units for the initial order.
    std::vector<int32_t> members;
    const bool squadron = space_launch ? squadron_members(host_->types(), type, members)
                                       : host_->company_members(type, members) && !members.empty();
    if (squadron) return host_->spawn_squadron(type, members, owner, origin, facing, launched, rng, ordered);
    // Single ship: the first free spot on rings r = 0, 200, ..., 800 around the flyout point, 45 degree steps
    // [port: "free" = no live battle unit within 100 units] (BattleHangarGlue::ring_spot).
    std::vector<Vec3> occupied;
    std::vector<BattleHangarWriteHost::UnitRow> rows;
    host_->unit_rows(rows);
    for (const BattleHangarWriteHost::UnitRow& u : rows)
        if (u.live && store.alive(u.h)) occupied.push_back(store.position(u.h));
    Vec3 at;
    const bool found = BattleHangarGlue::ring_spot(ring_center, occupied, at);
    // #327 t05 (0x595650 [H]): a space launch tests every ring spot and creates the ship only on one that passes; with
    // none free nothing is created (the unbound launch rolls back in HangarSystem::clear_requests).
    if (!found && space_launch) return objects::kNoObjectId;
    const objects::ObjectId id = host_->spawn_unit(type, at, facing, owner);
    if (id == objects::kNoObjectId) return objects::kNoObjectId;
    if (host_->unit_movable(id)) ordered.push_back(id);
    return id;
}

void BattleHangarWorks::launches(objects::ObjectStore& store, SimRng& rng) {
    th::HangarSystem* const hangars = sys_.hangars;
    if (!hangars) return;
    const uint32_t frame = host_->frame();
    // with the Hangar stream on, each carrier's entry / bay draws come from its own counter-based stream.
    uint32_t seed = 0;
    if (host_->hangar_stream(seed)) {
        const th::HangarSystem::StreamOf own = [seed, frame](th::ObjectId carrier) {
            return tactical::services::stream_rng(seed, frame, tactical::services::StreamId::Hangar,
                                                  static_cast<uint64_t>(static_cast<uint32_t>(carrier)));
        };
        hangars->update(frame, rng, &own);
    } else {
        hangars->update(frame, rng);
    }
    const std::vector<th::LaunchRequest> requests(hangars->launches().begin(), hangars->launches().end());
    for (const th::LaunchRequest& r : requests) {
        if (r.type < 0) continue;
        if (r.land) {  // a land structure's unit
            land_launch(store, r, rng);
            continue;
        }
        std::vector<objects::ObjectId> ordered;
        const objects::ObjectId bound = spawn(store, r.type, r.owner, sv(r.origin), sv(r.facing), sv(r.flyout), true, rng, ordered, true);
        if (bound == objects::kNoObjectId) continue;
        hangars->bind_launch(r.serial, bound);
        ++s_->launches;
        std::vector<int32_t> squad_members;
        const bool squadron = squadron_members(host_->types(), r.type, squad_members);  // #327 t05: Squadron_Units only (0x594dc0)
        // #50 t06 (§2.5 [H]): a single ship's launch (the faction's Reinforcements_Enroute_SFXEvent for the local player).
        if (!squadron) host_->present(PresentationEventKind::HangarLaunch, r.owner, bound, r.type, 0);
        // Initial order (STATION_HANGARS_SOUND §2.5): escort -> guard the carrier (order kind 3 with the carrier as target;
        // block flags 0x02, slot goal = the carrier, Guard_Chase_Range, followed by the movement layer); else (a
        // station, or the carrier already gone) a formation move to the flyout point. S7 t25 (FIGHTER_FLYING §4.10 E): a
        // single launched ship (no Squadron_Units) gets no move order.
        if (!ordered.empty() && squadron) {
            BattleHangarWriteHost::UnitRef c;
            const bool carrier = r.escort && host_->find_unit(r.carrier, c) && c.live && store.alive(c.h);
            if (carrier) {
                // the move carries the carrier as its object goal (Coordinator::Move_To kind 3): the movement layer
                // follows it (A1_READINGS §33.4.1).
                host_->order_guard(ordered, store.position(c.h), r.carrier, rng);
            } else {
                host_->order_move(ordered, sv(r.flyout), rng);
            }
        }
    }
    hangars->clear_requests();
    // r3g t03 (signal 10): a land unit that has finished its exit move has left its structure (Close).
    for (const objects::ObjectId id : hangars->leaving_units())
        if (host_->move_done(id)) hangars->unit_left(id, frame);
}

void BattleHangarWorks::land_launch(objects::ObjectStore& store, const th::LaunchRequest& r, SimRng& rng) {
    // r3g t03 (0x594dc0 land branch): the unit (or a company: its members at the spawn point, then the team container) at
    // the spawn point with the spawn facing, spawned flag, then a move to the fly-out point (along the facing).
    // #44 t02 (Spawn_Garrison_On_Load, 0x593960 [H]): the bulk spawn (no leaving unit) creates its units at the fly-out
    // point itself, with the same facing, and gives them no move.
    const Vec3 at = r.leaving ? sv(r.origin) : sv(r.flyout);
    std::vector<objects::ObjectId> ordered;
    objects::ObjectId bound = objects::kNoObjectId;
    std::vector<int32_t> members;
    if (host_->company_members(r.type, members) && !members.empty()) {
        bound = spawn(store, r.type, r.owner, at, sv(r.facing), at, true, rng, ordered);
    } else {
        bound = host_->spawn_unit(r.type, at, sv(r.facing), r.owner);
        BattleHangarWriteHost::UnitRef u;
        if (host_->find_unit(bound, u)) {
            host_->mark_hangar_spawned(bound);  // spawned (+0x3a2 |= 2)
            if (host_->unit_movable(bound)) ordered.push_back(bound);
        }
    }
    if (bound == objects::kNoObjectId) return;
    sys_.hangars->bind_launch(r.serial, bound);
    ++s_->launches;
    if (r.leaving && !ordered.empty()) host_->order_move(ordered, sv(r.flyout), rng);
}

const BattleHolsterType* BattleHangarWorks::holster_type(objects::TypeIndex t) {
    const objects::GameObjectTypes& types = host_->types();
    if (t >= types.size() || !sys_.holster_types) return nullptr;
    std::vector<BattleHolsterType>& cache = *sys_.holster_types;
    if (cache.size() != types.size()) cache.resize(types.size());
    BattleHolsterType& h = cache[t];
    if (!h.known) {
        h.known = 1;
        constexpr uint32_t kFps = 30;
        h.desc.transition_frames = th::holster_frames(types.get(t, objects::tags::Holster_Transition_Time_In_Secs), kFps);
        h.desc.min_drawn_frames = th::holster_frames(types.get(t, objects::tags::Holster_Minimum_Drawn_Time_In_Secs), kFps);
        h.desc.disable_engine_loops = types.get(t, objects::tags::Holster_Disable_Engine_Loops);
        h.bone = std::string(ascii_trim(types.get(t, objects::tags::Holster_Weapon_Bone_Name)));
        h.has_bone_name = h.bone.empty() ? 0 : 1;
    }
    return &h;
}

void BattleHangarWorks::holster_attach(const objects::ObjectStore& st, objects::ObjectHandle h, objects::ObjectId id) {
    // Initialise (0x6355c0) / placed (0x635180): only for an object that carries HOLSTER_WEAPON in its current behaviour
    // list and whose model has Holster_Weapon_Bone_Name (BattleCatalog model data); else the behaviour does nothing.
    if (!st.alive(h) || !st.has_behavior(h, objects::beh::HolsterWeapon)) return;
    const BattleHolsterType* ht = holster_type(st.type(h));
    if (!ht || !ht->has_bone_name) return;
    if (host_->model_bone(st, h, ht->bone) <= 0) return;
    sys_.loops->holster_attach(id, host_->frame());
}

void BattleHangarWorks::adopt(const objects::ObjectStore* st, objects::ObjectHandle h, objects::ObjectId id, uint32_t type, bool engine_loop,
                              SimRng& rng) {
    if (st) holster_attach(*st, h, id);  // before mode enter, so a holster hero starts suppressed (no hum)
    const uint32_t frame = host_->frame();
    if (engine_loop) sys_.loops->mode_enter(id, frame);
    th::HangarSystem* const hangars = sys_.hangars;
    const std::vector<int32_t>* const desc = sys_.hangar_desc;
    if (!hangars || !desc || type >= desc->size() || (*desc)[type] < 0) return;
    // #414: ObjectStore::attach already made SPAWN_SQUADRON's interval-30 first-due draw; reuse it rather than drawing twice.
    static const objects::BehaviorTypeId kSpawnSquadron = objects::behavior_type_id("SPAWN_SQUADRON");
    std::optional<uint32_t> due;
    if (st && st->alive(h) && kSpawnSquadron != objects::kNoBehavior)
        if (const uint32_t bi = st->behavior_index(h, kSpawnSquadron); bi != objects::kNone)
            due = st->behavior_next_service(h, bi);
    if (hangars->add_carrier(id, static_cast<uint32_t>((*desc)[type]), frame, &rng, due)) {
        s_->used = true;
        if (host_->spawn_off()) hangars->set_spawn_enabled(id, false);  // bkg3 b0028: +0x3CB = 0 (tactical_battle.hpp)
    }
}

void BattleHangarWorks::engine_service() {
    // SP5: the per-unit inputs come from the host's const reads (gathered in parallel there); EngineLoops (sorted records,
    // an op list) is then serviced serially in unit order.
    std::vector<BattleHangarWriteHost::EngineInput> in;
    host_->engine_inputs(in);
    const uint32_t frame = host_->frame();
    for (const BattleHangarWriteHost::EngineInput& e : in) {
        if (e.kind == 1) sys_.loops->locomotor_service(e.id, e.speed, e.flag, frame);
        else if (e.kind == 2) sys_.loops->walk_service(e.id, e.flag, frame);
    }
}

void BattleHangarWorks::holster_service(const objects::ObjectStore& st) {
    // Service 0x635750 (interval 1), ascending id. Engaged: a current attack target (0x397a40), a running Berserker (SAP
    // +0x2cc), the current clip ATTACK / SPINMOVE, or a hero clash (+0x3b4, kUnitHeroClash). cu8j t03
    // (CU8F_T01_T02_T07_RE §2.6 / §2.7): a thrown saber is in flight from the throw up to and including the ability's end
    // (the stand-in scheduled by saber_schedule); on the end frame the service still sees it in flight, so the held draw
    // transition clears and the hum is unsuppressed on the next frame, as in retail.
    th::EngineLoops& loops = *sys_.loops;
    const uint32_t frame = host_->frame();
    std::vector<BattleHangarWriteHost::UnitRow> rows;
    host_->unit_rows(rows);
    for (const BattleHangarWriteHost::UnitRow& u : rows) {
        const objects::ObjectId id = u.id;
        if (!u.live || !loops.has_holster(id) || !st.alive(u.h)) continue;
        const BattleHolsterType* ht = holster_type(st.type(u.h));
        if (!ht) continue;
        const bool engaged = host_->holster_engaged(id);
        // the scheduled throw, then the service (the saber in flight from the throw to the ability's end), then
        // the catch snap (only a real catch) and the end.
        loops.saber_service(id, frame, true);
        loops.holster_service(id, ht->desc, engaged, loops.saber_in_flight(id), frame);
        loops.saber_service(id, frame, false);
    }
}

void BattleHangarWorks::saber_throw_service(const objects::ObjectStore& st) {
    // cu8k t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.7 items 1, 2, 4): the throw at SWORD_THROW's half (kSaberThrowDelay [M]); from the
    // throw + 6 SWORD_CONTROL: the saber gone (expired / detonated) -> the ability ends now; within Catch_Dist (3D, the
    // thrower's position to the saber's) -> SWORD_CATCH (snap drawn now) and the end 11 frames later. A thrower that is
    // gone drops its record (the saber flies on as a projectile).
    std::vector<BattleHangarState::SaberThrow>& sabers = s_->sabers;
    if (sabers.empty()) return;
    th::EngineLoops& loops = *sys_.loops;
    const uint32_t frame = host_->frame();
    size_t w = 0;
    for (size_t k = 0; k < sabers.size(); ++k) {
        BattleHangarState::SaberThrow& s = sabers[k];
        BattleHangarWriteHost::UnitRef u;
        bool keep = host_->find_unit(s.thrower, u) && u.live && st.alive(u.h) && host_->in_combat(s.thrower);
        // r3h t01 (§2.7 item 2): SWORD_THROW finishes 5 frames after the throw -> SWORD_CONTROL (0x6d) loops (speed 1)
        // while the saber flies. [port] blend 0.1 (as the throw); SWORDSPIN (0x6f) on the saber needs a model row the
        // port's saber projectile does not have.
        if (keep && s.serial != 0 && s.end_frame == 0 && frame == s.throw_frame + 5) host_->play_clip(s.thrower, 0x6d, true, 1.0f, 0.1f);
        if (keep && s.serial == 0) {
            if (frame >= s.throw_frame) {
                // Spawn_Projectile 0x54ade0: shooter the thrower, target the recorded object, fire-at point T, max travel =
                // the Saber_Name type's Projectile_Max_Flight_Distance (+ radius + |dz|). [port] spawned at the thrower's
                // target point (position + Ranged_Target_Z_Adjust): retail's spawn point is about 19 units off (a bone).
                s.serial = s.projectile >= 0 ? host_->launch_saber(s) : 0u;
                if (s.serial == 0) {  // spawn failure: the ability ends
                    loops.saber_resolve(s.thrower, 0u, frame);
                    keep = false;
                }
            }
        } else if (keep && s.end_frame != 0) {
            keep = frame < s.end_frame;
        } else if (keep && frame >= s.throw_frame + 6) {
            Vec3 sp;
            if (!host_->saber_position(s.serial, sp)) {  // gone: end now (epsilon 0: the saber stepped before)
                loops.saber_resolve(s.thrower, 0u, frame);
                keep = false;
            } else {
                const Vec3 me = host_->combat_position(s.thrower);
                const float dx = sp.x - me.x, dy = sp.y - me.y, dz = sp.z - me.z;
                if (s.catch_dist > 0.0f && dx * dx + dy * dy + dz * dz < s.catch_dist * s.catch_dist) {
                    s.end_frame = frame + 11u;  // SWORD_CATCH (30 frames at speed 3) finishes at the 10th advance after its play
                    loops.saber_resolve(s.thrower, frame, s.end_frame);
                    host_->play_clip(s.thrower, 0x6e, false, 3.0f, 0.1f);  // SWORD_CATCH (0x6e), speed 3 [port: blend 0.1]
                }
            }
        }
        if (!keep) continue;
        if (w != k) sabers[w] = sabers[k];
        ++w;
    }
    sabers.resize(w);
}

}  // namespace alamo::sim
