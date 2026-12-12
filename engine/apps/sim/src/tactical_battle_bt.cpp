// --- battle host (BT pass): battle setup / transition rules of legacy docs/re/TACTICAL_GAPS.md §4 (BATTLE_TRANSITIONS §7 items
// 2, 6, 8, 9) and the build-pad combat units / TacticalBuild / TacticalSell of L1_S4_REMAINING §3.6 (tactical_battle.hpp
// "battle host (BT pass)" blocks). Serial code; synced draws: retreat attrition (one inline draw per eligible unit) and the
// hard-point draws of AbilitySystem::add_unit for pad objects.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/data/values.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/terrain/chunk.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/map_spawn.hpp"
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"
#endif
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
#include "alamo/ai/tactical/threat_grid.hpp"
#endif
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/tactical/movement/special_locomotors.hpp"
#include "alamo/tactical/movement/ted_grid.hpp"
#include "alamo/tactical/movement/unit_params.hpp"

namespace alamo::sim {

namespace tc = alamo::tactical::combat;
namespace mv = alamo::tactical::movement;
namespace cmd = alamo::commands;
namespace ta = alamo::tactical::abilities;

namespace {

bool iequal_trim(std::string_view a, std::string_view b) { return ascii_iequals(ascii_trim(a), ascii_trim(b)); }

objects::BehaviorTypeId pad_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("TACTICAL_BUILD_OBJECTS");
    return id;
}
objects::BehaviorTypeId uc_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("TACTICAL_UNDER_CONSTRUCTION");
    return id;
}

}  // namespace

bool TacticalBattle::bt_is_super_weapon(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    return type < types.size() && types.has_behavior(type, objects::BehaviorSet::Space, objects::beh::TacticalSuperWeapon);
}

// ---- force split (constructor) ----------------------------------------------------------------------------------

void TacticalBattle::bt_force_split() {
    if (space_) {
        // §4.6: bit 0x2c of the space bitset = TACTICAL_SUPER_WEAPON -> split rule 1: a super-weapon always starts.
        for (Participant& p : parts_)
            if (p.reserve && !p.starbase && !p.structure && bt_is_super_weapon(p.type)) p.reserve = false;
        return;
    }
    // §4.2 land split 0x2bc6a0: the defender's surface units all start (no cap); the attacker = lead unit or raid force.
    if (skirmish_map()) return;  // skai: a skirmish has no invasion: both slots' starting units start
    std::vector<uint32_t> att;  // attacker participants, request order (start list first, then reserve)
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < parts_.size(); ++i) {
            const Participant& p = parts_[i];
            if (p.side == 1 && !p.starbase && !p.structure && p.reserve == (pass == 1)) att.push_back(i);
        }
    if (att.size() <= 1) return;
    const BattleCatalog::TransitionConstants& k = catalog_->transition_constants();
    // Raid test 0x432e20: required faction, every member free or limited, 1 <= limited <= max, heroes <= max.
    {
        bool raid = k.raid_limited_mask != 0 || k.raid_free_mask != 0;
        if (raid && !k.raid_required_faction.empty()) {
            const int32_t pl = req_.info.attacker;
            std::string faction;
            if (pl >= 0 && static_cast<size_t>(pl) < galaxy_->players().size()) {
                const uint32_t f = galaxy_->players()[static_cast<size_t>(pl)].faction;
                if (f < galaxy_->rules().factions.size()) faction = galaxy_->rules().factions[f].name;
            }
            raid = iequal_trim(faction, k.raid_required_faction);
        }
        int32_t limited = 0, heroes = 0;
        for (const uint32_t i : att) {
            if (!raid) break;
            const galactic::ConflictTypeInfo& ti = rules_->type(parts_[i].type);
            if (ti.hero) ++heroes;
            if ((ti.categories & k.raid_free_mask) != 0) continue;  // [M] free mask tested first
            if ((ti.categories & k.raid_limited_mask) != 0) ++limited;
            else raid = false;
        }
        raid = raid && limited >= 1 && limited <= k.raid_max_limited && heroes <= k.raid_max_heroes;
        if (raid) {
            bt_raid_ = true;
            for (const uint32_t i : att) parts_[i].reserve = false;
            return;
        }
    }
    // Lead unit 0x29c0c0: (a) the first fleet lead (galactic UI record +0x32, #515; [port] the forced type of a linked
    // battle is the ConflictManager's split), (b) Preferred_Pathfinder_Types in order, non-heroes first, then heroes;
    // (c) first non-hero, else first hero.
    const auto& gtypes = galaxy_->rules().types;
    auto name_of = [&](uint32_t t) -> std::string_view { return t < gtypes.size() ? std::string_view(gtypes[t].name) : std::string_view(); };
    uint32_t lead = 0xFFFFFFFFu;
    for (const uint32_t i : att)
        if (galaxy_->pathfinder(parts_[i].galactic)) {
            lead = i;
            break;
        }
    for (const std::string& want : k.preferred_pathfinder_types) {
        if (lead != 0xFFFFFFFFu) break;
        for (int hero = 0; hero < 2 && lead == 0xFFFFFFFFu; ++hero)
            for (const uint32_t i : att)
                if (rules_->type(parts_[i].type).hero == (hero == 1) && iequal_trim(name_of(parts_[i].type), want)) {
                    lead = i;
                    break;
                }
        if (lead != 0xFFFFFFFFu) break;
    }
    for (int hero = 0; hero < 2 && lead == 0xFFFFFFFFu; ++hero)
        for (const uint32_t i : att)
            if (rules_->type(parts_[i].type).hero == (hero == 1)) {
                lead = i;
                break;
            }
    for (const uint32_t i : att) parts_[i].reserve = i != lead;
}

// ---- pad types (setup) -------------------------------------------------------------------------------------------

void TacticalBattle::prepare_models(const BattleCatalog& catalog, const galactic::GalacticSim& galaxy, const galactic::ConflictRules& rules,
                                    const galactic::BattleRequest& request, const terrain::MapData& map, const ParallelFor& pf) {
    const objects::GameObjectTypes& types = catalog.types();
    const bool space = request.info.kind == galactic::ConflictKind::Space;
    std::vector<uint32_t> list;
    std::vector<uint8_t> listed(types.size(), 0);
    auto use = [&](uint32_t t) {
        if (t < types.size() && !listed[t]) {
            listed[t] = 1;
            list.push_back(t);
        }
    };
    const objects::ObjectStore& gs = galaxy.store();
    for (const galactic::BattleForces& f : request.forces)
        for (const std::vector<objects::ObjectHandle>* hs : {&f.start, &f.reserve})
            for (const objects::ObjectHandle h : *hs) {
                if (!gs.alive(h)) continue;
                const auto t = static_cast<uint32_t>(gs.type(h));
                const galactic::ConflictTypeInfo& ti = rules.type(t);
                use(t);
                for (const auto& [mt, n] : ti.members) use(mt);
            }
    const TypeCrcIndex& index = catalog.type_crc_index();
    const auto placed = [&](objects::TypeIndex t) {
        use(static_cast<uint32_t>(t));
        if (pad_behavior() == objects::kNoBehavior || !types.has_behavior(t, objects::BehaviorSet::Union, pad_behavior())) return;
        for (const objects::ListTag* tag : {&objects::tags::Tactical_Buildable_Objects_Multiplayer, &objects::tags::Tactical_Buildable_Objects_Campaign})
            for (const std::string_view tok : types.get(t, *tag)) {
                const objects::TypeIndex uc = types.raw().find(tok);
                if (uc == objects::kNone || uc >= types.size()) continue;
                use(static_cast<uint32_t>(uc));
                const objects::TypeIndex ft = types.resolve_name(types.get(uc, objects::tags::Tactical_Buildable_Constructed));
                if (ft != objects::kNone) use(static_cast<uint32_t>(ft));
            }
    };
    for (const terrain::ObjectPlacement& pl : map.objects) {
        const objects::TypeIndex t = index.find(pl.type_crc);
        if (t == objects::kNone || t >= types.size()) continue;
        placed(t);
        // #109: a land skirmish team marker becomes the pad (or point) of its slot's faction in the setup's prepass
        // (bt_map_prepass): every faction's entry of its Marker_For_Specific_Object_Type counts as placed.
        for (const std::string_view tok : types.get(t, objects::tags::Marker_For_Specific_Object_Type)) {
            const objects::TypeIndex x = types.resolve_name(ascii_trim(tok));
            if (x != objects::kNone && x < types.size()) placed(x);
        }
    }
    // #109: the types setup adds after the map's (TacticalBattle::hg_add_types, up to three passes): every listed type's
    // tactical production lists (both), its Company_Units / Squadron_Units members, its spawner tech lists (Starting /
    // Reserve_Spawned_Units_Tech_0..5) and its Next_Level_Base. A superset is harmless (the cache is a memo of the model
    // files); what it covers no longer loads inside the first battle tick.
    {
        const objects::ListTag* kLists[] = {
            &objects::tags::Tactical_Buildable_Objects_Multiplayer, &objects::tags::Tactical_Buildable_Objects_Campaign,
            &objects::tags::Company_Units, &objects::tags::Squadron_Units,
            &objects::tags::Starting_Spawned_Units_Tech_0, &objects::tags::Starting_Spawned_Units_Tech_1,
            &objects::tags::Starting_Spawned_Units_Tech_2, &objects::tags::Starting_Spawned_Units_Tech_3,
            &objects::tags::Starting_Spawned_Units_Tech_4, &objects::tags::Starting_Spawned_Units_Tech_5,
            &objects::tags::Reserve_Spawned_Units_Tech_0, &objects::tags::Reserve_Spawned_Units_Tech_1,
            &objects::tags::Reserve_Spawned_Units_Tech_2, &objects::tags::Reserve_Spawned_Units_Tech_3,
            &objects::tags::Reserve_Spawned_Units_Tech_4, &objects::tags::Reserve_Spawned_Units_Tech_5};
        size_t done = 0;
        for (int pass = 0; pass < 3 && done < list.size(); ++pass) {
            const size_t end = list.size();
            for (size_t i = done; i < end; ++i) {
                const auto ti = static_cast<objects::TypeIndex>(list[i]);
                for (const objects::ListTag* tag : kLists)
                    for (const std::string_view tok : types.get(ti, *tag)) {
                        const objects::TypeIndex x = types.resolve_name(ascii_trim(tok));
                        if (x != objects::kNone) use(static_cast<uint32_t>(x));
                    }
                const std::string_view next = ascii_trim(types.get(ti, objects::tags::Next_Level_Base));
                if (!next.empty())
                    if (const objects::TypeIndex x = types.resolve_name(next); x != objects::kNone) use(static_cast<uint32_t>(x));
            }
            done = end;
        }
    }
    catalog.preload(list, space,
                    BattleCatalog::kPreloadBones | BattleCatalog::kPreloadAvoid | (space ? 0u : BattleCatalog::kPreloadExtents), pf);
}

void TacticalBattle::bt_add_pad_types(const terrain::MapData& map) {
    if (pad_behavior() == objects::kNoBehavior) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const TypeCrcIndex& index = catalog_->type_crc_index();
    std::vector<uint32_t> pads;
    for (const terrain::ObjectPlacement& pl : map.objects) {
        const objects::TypeIndex t = index.find(pl.type_crc);
        if (t == objects::kNone || t >= types.size() || !types.has_behavior(t, objects::BehaviorSet::Union, pad_behavior())) continue;
        if (std::find(pads.begin(), pads.end(), t) == pads.end()) pads.push_back(t);
    }
    const size_t before = types_used_.size();
    auto use = [this](uint32_t t) {
        if (std::find(types_used_.begin(), types_used_.end(), t) == types_used_.end()) types_used_.push_back(t);
    };
    for (const uint32_t pt : pads)
        for (const std::string_view tok : types.get(pt, buildable_list_tag())) {
            const objects::TypeIndex uc = types.raw().find(tok);
            if (uc == objects::kNone || uc >= types.size()) continue;  // a faction name (row header)
            use(uc);
            const objects::TypeIndex ft = types.resolve_name(types.get(uc, objects::tags::Tactical_Buildable_Constructed));
            if (ft != objects::kNone && ft < types.size()) use(ft);
        }
    if (!cfg_.skirmish && !pads.empty()) {  // §9.4: the finished types bt_pad_restore may create
        // #916: a new battle takes them from the planet's records; a rebuilt one was given the saved battle's list.
        if (pad_records_ && pad_restore_) {
            pad_start_types_.clear();
            for (const PadRecord& r : *pad_records_)
                if (r.type < types.size() && std::find(pad_start_types_.begin(), pad_start_types_.end(), r.type) == pad_start_types_.end())
                    pad_start_types_.push_back(r.type);
        }
        for (const uint32_t t : pad_start_types_)
            if (t < types.size()) use(t);
    }
    if (types_used_.size() != before) tables_extend();
}

// ---- pad objects as battle units -----------------------------------------------------------------------------------

uint32_t TacticalBattle::bt_adopt_built(TacticalMode& mode, objects::ObjectHandle h, int32_t owner, float health_fraction, SimRng* rng,
                                        bool map, uint32_t container) {
    objects::ObjectStore& st = mode.primary();
    if (!st.alive(h) || !abilities_ || !rng) return 0xFFFFFFFFu;
    const uint32_t t = static_cast<uint32_t>(st.type(h));
    if (std::find(types_used_.begin(), types_used_.end(), t) == types_used_.end()) return 0xFFFFFFFFu;  // not in the tables
    Participant p;
    p.galactic_id = objects::kNoObjectId;
    p.owner = owner;
    p.type = t;
    p.side = owner_side(owner);
    p.deployed = true;
    p.built = true;
    p.map = map;
    p.third = map && owner != req_.info.defender && owner != req_.info.attacker && owner_side(owner) < 2;  // slots 2.. count
    p.pop = 0.0f;
    const auto& gt = galaxy_->rules().types;
    p.power = t < gt.size() ? gt[t].ai_combat_power : 0.0f;
    p.spawned = p.alive = 1;
    const auto pi = static_cast<uint32_t>(parts_.size());
    parts_.push_back(p);
    Unit u;
    u.id = st.id(h);
    u.h = h;
    u.participant = pi;
    u.type = t;
    u.side = p.side;
    const bool member = container < containers_.size();  // OI host: a wingman joining a team
    u.movable = (map || member) && mode.movable(h);  // pad objects are structures [port: never given to MovementSystem]
    bool leader = false;  // the first member of an empty team leads it (bt_spawn_company's rule)
    if (member) {
        u.container = container;
        leader = containers_[container].alive == 0;
        ++containers_[container].alive;
    }
    u.power = p.power;
    if (u.movable) {  // §3.1: a map-placed unit with a locomotor
        mv::UnitDesc md = mv::unit_desc_from_type(catalog_->types(), t);
        md.locomotor = mv::locomotor_kind_from_type(catalog_->types(), t, space_ ? mv::MoveMode::Space : mv::MoveMode::Land);
        const Vec3 pos = st.position(h), f = st.facing(h);
        md.id = u.id;
        md.pos = {pos.x, pos.y};
        md.z = pos.z;
        md.yaw_deg = dmath::atan2(f.y, f.x) * (180.0f / dmath::kPiF);
        md.owner = owner;
        mv_type_extents(md, t);  // s78n t20
        movement_->add_unit(md);
    }
    tc::UnitSpawn cs;
    cs.id = u.id;
    cs.desc = desc_of(t);
    cs.owner = owner;
    cs.position = tactical::Vec3{st.position(h).x, st.position(h).y, st.position(h).z};
    cs.facing = tactical::Vec3{st.facing(h).x, st.facing(h).y, st.facing(h).z};
    cs.health_fraction = std::clamp(health_fraction, 0.0f, 1.0f);
    if (member && !space_) {  // land team members join combat with their team (see bt_spawn_company)
        cs.team = static_cast<uint32_t>(containers_[container].id);
        cs.team_leader = leader;
    }
    if (member && space_) cs.damage_team = static_cast<uint32_t>(containers_[container].id);  // s78g t06 (see deploy)
    abilities_->add_unit(cs, cs.desc, frame_, *rng, member ? containers_[container].id : tc::kNoObject);
    u.range = combat_->attack_range(u.id);
    const auto it = std::lower_bound(units_.begin(), units_.end(), u.id, [](const Unit& a, objects::ObjectId v) { return a.id < v; });
    const Unit& placed = *units_.insert(it, u);
    hg_adopt(placed, *rng);  // hangars: engine mode enter, SPAWN_SQUADRON add_carrier (attach order)
    ++stats_.spawned;
    s4_register(mode, placed);
    l1_register(mode, placed.h, static_cast<int32_t>(placed.type));
    bt_used_ = true;
    return pi;
}

void TacticalBattle::bt_pad_health() {
    size_t w = 0;
    for (size_t i = 0; i < bt_ramps_.size(); ++i) {
        const UcRamp r = bt_ramps_[i];
        const Unit* u = unit_by_id(r.id);
        if (!u || !u->alive || !combat_->has_unit(r.id) || !combat_->alive(r.id)) continue;
        const float mh = combat_->max_health(r.id);
        combat_->set_health(r.id, std::min(mh, combat_->health(r.id) + r.rate));  // vf6: health += rate
        bt_ramps_[w++] = r;
    }
    bt_ramps_.resize(w);
}

float TacticalBattle::build_cost(objects::TypeIndex uc_type, int32_t player) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (uc_type >= types.size()) return 0.0f;
    // t50 0x3744e0: the base price 0x3743f0 (tactical_price; a skirmish pad: _Multiplayer alone, and no factor)
    int32_t c = tactical_price(uc_type);
    // mcx4 t07 (Q7.2): the corrupted battle planet's pad price factor, truncated
    if (const float m = pad_price_factor(player); m != 1.0f) c = static_cast<int32_t>(static_cast<float>(c) * m);
    return static_cast<float>(c);
}

int32_t TacticalBattle::tactical_price(objects::TypeIndex type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return 0;
    // Both are int fields (the float view of an int field is 0). Any skirmish, land or space (0x28afb0): _Multiplayer alone.
    if (cfg_.skirmish) return std::max(0, types.get(type, objects::tags::Tactical_Build_Cost_Multiplayer));
    int32_t c = types.get(type, objects::tags::Tactical_Build_Cost_Campaign);
    if (c < 1) c = types.get(type, objects::tags::Tactical_Build_Cost_Multiplayer);  // 0x3743f0: "below 1" (int field)
    return std::max(0, c);
}

float TacticalBattle::pad_price_factor(int32_t player) const {
    if (cfg_.skirmish || player < 0 || !galaxy_) return 1.0f;
    return galaxy_->tactical_corruption_multiplier(req_.info.planet, player, galactic::GalacticSim::TacticalCorruption::PadPrice);
}

cmd::RejectReason TacticalBattle::ai_tactical_build(TacticalMode& mode, uint8_t player, objects::ObjectId pad, objects::TypeIndex type,
                                                    SimRng& rng) {
    const cmd::RejectReason r = tactical_build(mode, player, pad, type, rng, true);
    // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" step 5): a TF Build whose build left no UC object raises signal
    // 0x22 on the pad [port: not modelled] and credits the base price 0x3743f0 (no planet factor) back to the player,
    // not to the plan's escrow (0x27f370, +cost, notify 0).
    if (r != cmd::RejectReason::None && credits_add_) {
        if (const float base = build_cost(type); base > 0.0f) credits_add_(static_cast<int32_t>(player), base);
    }
    return r;
}

cmd::RejectReason TacticalBattle::tactical_build(TacticalMode& mode, uint8_t player, objects::ObjectId pad, objects::TypeIndex type,
                                                 SimRng& rng, bool ai) {
    using R = cmd::RejectReason;
    if (finished_ || !combat_) return R::NotAllowed;
    bt_rng_ = &rng;
    objects::ObjectStore& st = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::ObjectHandle ph = st.find(pad);
    if (!st.alive(ph) || pad_behavior() == objects::kNoBehavior || !st.has_behavior(ph, pad_behavior()) || type >= types.size())
        return R::InvalidTarget;
    if (pad_contents(pad) != objects::kNoObjectId) return R::NotAllowed;  // UC present / built present
    if (fog() && fog_object_hidden(static_cast<int32_t>(player), pad, true)) return R::NotAllowed;  // pad fogged (0x35f470)
    const int32_t owner = st.owner(ph);
    // q6 t19 (AI_TACTICAL §7.5.1): 0x39a230(pad, player) = relation(player -> pad owner) == 0. A Neutral-owned (relation 2)
    // pad is not allied, for humans and AI alike; the structure belongs to the builder, the pad keeps its owner.
    if (owner < 0 || !bt_allied(static_cast<int32_t>(player), owner)) return R::NotAllowed;  // "not owned by an ally"
    if (const PadState* s = pad_state(pad); s && s->cooldown_end > frame_) return R::NotAllowed;
    if (uc_behavior() == objects::kNoBehavior || !types.has_behavior(type, objects::BehaviorSet::Union, uc_behavior())) return R::InvalidUnit;
    // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" step 4, §7.3): 0x42edf0 charges only a human (the "Can't afford"
    // test and the TacticalBuildEvent execute 0x5d78a0, charge 1, with 0x3744e0). An AI player builds with charge 0 in
    // every mode: its plan paid the pad price at accept (0x6c2d60) into an escrow, which this build's TF Build drew down
    // (tactical_ai.cpp). That accept charge is the single-frame drop of the retail skirmish traces (skai t09: Utapau AV
    // turret + Mineral Processor -1650 in one frame; Geonosis extractors); campaign land battles pay the same way.
    if (!ai) {
        const float cost = build_cost(type, static_cast<int32_t>(player));
        const float have = credits_get_ ? credits_get_(static_cast<int32_t>(player)) : 0.0f;
        if (cost > have) return R::CannotAfford;
        if (cost > 0.0f && credits_add_) credits_add_(static_cast<int32_t>(player), -cost);  // execute 0x5d78a0: charge 1
    }
    pad_build_sfx_ = true;  // a command start plays the builder's line (presentation feed only)
    const int32_t started = pad_build(mode, pad, type, false, static_cast<int32_t>(player));
    pad_build_sfx_ = false;
    return started == 1 ? R::None : R::NotAllowed;
}

cmd::RejectReason TacticalBattle::tactical_sell(TacticalMode& mode, uint8_t player, objects::ObjectId object) {
    using R = cmd::RejectReason;
    if (finished_) return R::NotAllowed;
    objects::ObjectStore& st = mode.primary();
    PadState* s = nullptr;
    for (PadState& p : pads_)
        if (p.built == object && object != objects::kNoObjectId) s = &p;
    const objects::ObjectHandle h = st.find(object);
    if (!s || !st.alive(h)) return R::InvalidUnit;
    if (st.owner(h) != static_cast<int32_t>(player)) return R::NotOwner;
    if (s->locked) return R::NotAllowed;  // silently refused while locked (the only reader of the lock)
    const objects::TypeIndex bt = st.type(h);
    const objects::ObjectHandle ph = st.find(s->pad);
    const float refund = pad_sell_refund(st, *s, bt);
    if (refund > 0.0f && credits_add_) credits_add_(static_cast<int32_t>(player), refund);
    // Release 0x42ecd0: no cooldown; then the object is killed [port: removed from the battle at once].
    s->built = objects::kNoObjectId;
    s->built_type = objects::kNone;
    s->locked = false;
    // q6 t19 (AI_TACTICAL §7.5.1 item 4): a sale clears the slot and the persistence record but resets no ownership and
    // starts no cooldown: the pad keeps its owner until someone captures it (the capture rules of an empty pad).
    if (st.alive(ph)) pad_persist(st, ph, bt, st.position(h), false);  // §9.4: the sale removes the persistent record (the object's x, y)
    if (st.alive(ph)) play_battle_clip(s->pad, 0x75, false, 1.0f, 0.0f);  // release 0x42ecd0 plays Pad_Sell (L1_S4 §3.6)
    records_.pad_events_.push_back({PadEvent::Kind::Sold, false, object, objects::kNoObjectId, bt, static_cast<int32_t>(player), st.position(h)});
    if (Unit* u = unit_by_id(object); u && u->alive) {
        remove_unit(mode, *u, RemovalCause::PadSale);  // #820
        return R::None;
    }
    rm_note(object, RemovalStep::Destroy);
    mode.destroy(h);
    return R::None;
}

float TacticalBattle::pad_sell_refund(const objects::ObjectStore& st, const PadState& s, objects::TypeIndex bt) const {
    // Refund: the UC entry whose constructed type matches (0x374590) x Tactical_Sell_Percentage (+0xa08).
    const objects::GameObjectTypes& types = catalog_->types();
    float cost = 0.0f;
    const objects::ObjectHandle ph = st.find(s.pad);
    if (st.alive(ph))
        for (const std::string_view tok : types.get(st.type(ph), buildable_list_tag())) {
            const objects::TypeIndex uc = types.raw().find(tok);
            if (uc == objects::kNone || uc >= types.size()) continue;
            if (types.resolve_name(types.get(uc, objects::tags::Tactical_Buildable_Constructed)) == bt) {
                cost = build_cost(uc);
                break;
            }
        }
    return std::floor(cost * (bt < types.size() ? types.get(bt, objects::tags::Tactical_Sell_Percentage) : 0.0f));
}

std::optional<int32_t> TacticalBattle::sell_refund(const objects::ObjectStore& st, uint8_t player, objects::ObjectId object) const {
    if (finished_ || object == objects::kNoObjectId) return std::nullopt;
    const PadState* s = nullptr;
    for (const PadState& p : pads_)
        if (p.built == object) s = &p;
    const objects::ObjectHandle h = st.find(object);
    if (!s || !st.alive(h) || st.owner(h) != static_cast<int32_t>(player) || !st.has_behavior(h, objects::beh::TacticalSell))
        return std::nullopt;
    return static_cast<int32_t>(pad_sell_refund(st, *s, st.type(h)));
}

// ---- HIJACK reserve ------------------------------------------------------------------------------------------------

bool TacticalBattle::can_add_reserve(uint32_t galactic_type) const {
    Participant p;
    p.type = galactic_type;
    for (const uint32_t t : spawn_types(p))
        if (std::find(types_used_.begin(), types_used_.end(), t) == types_used_.end()) return false;
    if (!rules_->type(galactic_type).members.empty() &&
        std::find(types_used_.begin(), types_used_.end(), galactic_type) == types_used_.end())
        return false;
    return true;
}

bool TacticalBattle::add_reserve(objects::ObjectHandle galactic, int32_t owner) {
    if (finished_) return false;
    const objects::ObjectStore& gs = galaxy_->store();
    if (!gs.alive(galactic) || (owner != req_.info.attacker && owner != req_.info.defender)) return false;
    const objects::ObjectId gid = gs.id(galactic);
    for (const Participant& p : parts_)
        if (!p.built && p.galactic_id == gid) return false;
    if (!can_add_reserve(static_cast<uint32_t>(gs.type(galactic)))) return false;
    const size_t n = parts_.size();
    add_participant(galactic, owner, owner_side(owner), true, false, false);
    if (parts_.size() == n) return false;
    bt_used_ = true;
    return true;
}

// q6 t19 (SKIRMISH_SETUP §3.1 item 1, 0x27fad0): a finished land or skirmish unit joins the player's reinforcement pool.
bool TacticalBattle::add_built_reserve(int32_t owner, uint32_t type, objects::ObjectId& key) {
    key = objects::kNoObjectId;
    if (finished_ || !can_add_reserve(type)) return false;
    Participant p;
    p.galactic_id = kBuiltReserveKeyBase + static_cast<objects::ObjectId>(parts_.size());
    p.owner = owner;
    p.type = type;
    p.side = owner_side(owner);
    p.reserve = true;
    p.built = true;  // no galactic counterpart: not in the battle result
    const galactic::ConflictTypeInfo& ti = rules_->type(type);
    p.pop = participant_pop(ti);  // pop(T, mode) 0x373500, land / space override
    const auto& types = galaxy_->rules().types;
    p.power = type < types.size() ? types[type].ai_combat_power : 0.0f;
    for (const auto& [mt, n] : ti.members)
        if (mt < types.size()) p.power += static_cast<float>(n) * types[mt].ai_combat_power;
    parts_.push_back(p);
    bt_used_ = true;
    key = p.galactic_id;
    return true;
}

// ---- retreat attrition (§4.9) ------------------------------------------------------------------------------------

void TacticalBattle::bt_retreat_attrition(uint8_t side, SimRng& rng) {
    const BattleCatalog::TransitionConstants& k = catalog_->transition_constants();
    const int32_t player = side_player(side);
    float p = space_ ? k.space_retreat_attrition : k.land_retreat_attrition;
    if (!space_) {
        // + Blockade_Run_Attrition_Factor when a fleet of another player orbits the planet with a non-transport member
        // [M: SpaceUnit / Squadron members], unless a retreating unit's type has Prevents_Blockade_Run_Attrition.
        bool blockade = false;
        for (int32_t o = 0; o < static_cast<int32_t>(galaxy_->players().size()) && !blockade; ++o) {
            if (o == player) continue;
            for (const uint32_t fi : galaxy_->fleets_at(req_.info.planet, o)) {
                const galactic::FleetState& f = galaxy_->fleets()[fi];
                for (const objects::ObjectHandle m : f.contents) {
                    const auto t = galaxy_->store().alive(m) ? static_cast<uint32_t>(galaxy_->store().type(m)) : galactic::kNoIndex;
                    if (t < galaxy_->rules().types.size() && (galaxy_->rules().types[t].kind == galactic::UnitKind::SpaceUnit ||
                                                              galaxy_->rules().types[t].kind == galactic::UnitKind::Squadron))
                        blockade = true;
                }
            }
        }
        if (blockade)
            for (const Unit& u : units_)
                if (retreat_side_unit(u, side) && u.alive && !u.retreated && catalog_->types().get(u.type, objects::tags::Prevents_Blockade_Run_Attrition))
                    blockade = false;
        if (blockade) p = std::min(1.0f, p + k.blockade_run_attrition);
    }
    const float r = 0.0f;  // [M] the retreating player's tactical list +0x160 (attrition reduction): no port source -> 0
    bt_attrition_ids_.clear();
    // Retreating units walked last to first; not a team container (containers are not units here), not a named hero,
    // with a galactic counterpart: one inline synced draw each, also at p = 0.
    for (size_t i = units_.size(); i-- > 0;) {
        const Unit& u = units_[i];
        if (!retreat_side_unit(u, side) || !u.alive || u.retreated || parts_[u.participant].built) continue;
        if (rules_->type(u.type).hero) continue;
        const float draw = rng.inline_unit_float();
        if (draw < p - r) bt_attrition_ids_.push_back(u.id);
    }
    if (!bt_attrition_ids_.empty()) bt_used_ = true;
}

void TacticalBattle::bt_apply_attrition(uint32_t frame) {
    // Killed through Take_Damage kind 1 (source CRC 0x5d5e0b6b) [port: CombatSystem::kill_unit, kind 1]: reported as deaths
    // of this tick's combat (consume_events), so the galactic write-back sees them like any death.
    for (const objects::ObjectId id : bt_attrition_ids_)
        if (combat_->has_unit(id) && combat_->alive(id)) {
            combat_->kill_unit(id, tc::kNoObject, 1, frame);
            ++bt_attrition_kills_;
        }
    bt_attrition_ids_.clear();
}

// ---- battle end: lead object (§4.8 step 4) -------------------------------------------------------------------------

void TacticalBattle::bt_battle_end() {
    if (bt_lead_ == objects::kNoObjectId || result_.winner < 0) return;
    const Unit* lead = nullptr;
    for (const Unit& u : units_)
        if (u.id == bt_lead_) lead = &u;
    if (!lead || !lead->alive || lead->retreated) return;
    const int32_t owner = parts_[lead->participant].owner;
    if (owner == result_.winner) return;
    bool killer = false;
    for (const Unit& u : units_)
        if (u.alive && !u.retreated && parts_[u.participant].owner == result_.winner && rules_->type(u.type).super_killer) killer = true;
    if (killer) {
        bt_sw_killed_ = true;
        const Participant& lp = parts_[lead->participant];
        if (!lp.built && std::find(result_.destroyed.begin(), result_.destroyed.end(), lp.galactic) == result_.destroyed.end())
            result_.destroyed.push_back(lp.galactic);
    } else {
        result_.retreated = result_.winner;  // the winner without a killer is the side that retreats
    }
}

// ---- battle host follow-up: TEAM containers (REMAINING_GAPS §3.4), landing reinforcement points (§3.3) --------------

std::string_view TacticalBattle::map_hint(objects::ObjectId id) const {
    const auto it = std::lower_bound(map_hints_.begin(), map_hints_.end(), id,
                                     [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
    return it != map_hints_.end() && it->first == id ? std::string_view(it->second) : std::string_view();
}

void TacticalBattle::note_container(size_t i) {
    if (i == containers_noted_) containers_noted_ = i + 1;  // noted in order (a gap keeps the table off: lookups scan)
    const objects::ObjectId id = containers_[i].id;
    if (id < 0 || id >= kContainerIds) return;
    const auto k = static_cast<size_t>(id);
    if (k >= container_by_id_.size()) container_by_id_.resize(k + 1 + container_by_id_.size() / 2, -1);
    if (container_by_id_[k] < 0) container_by_id_[k] = static_cast<int32_t>(i);  // keeps the first
}

void TacticalBattle::index_containers() {
    container_by_id_.clear();
    containers_noted_ = 0;
    for (size_t i = 0; i < containers_.size(); ++i) note_container(i);
}

const TacticalBattle::Container* TacticalBattle::container_of(objects::ObjectId id) const {
    if (id >= 0 && id < kContainerIds && containers_noted_ == containers_.size()) {
        const auto k = static_cast<size_t>(id);
        const int32_t j = k < container_by_id_.size() ? container_by_id_[k] : -1;
        if (j >= 0 && static_cast<size_t>(j) < containers_.size() && containers_[static_cast<size_t>(j)].id == id)
            return &containers_[static_cast<size_t>(j)];
        if (j < 0) return nullptr;  // noted: none
    }
    for (const Container& ct : containers_)  // container order (an id outside the table)
        if (ct.id == id) return &ct;
    return nullptr;
}

objects::TypeIndex TacticalBattle::representative_type(objects::ObjectId id) const {
    if (id == objects::kNoObjectId) return objects::kNone;
    const Container* ct = container_of(id);
    if (!ct) return objects::kNone;
    return ct->team && ct->type != 0xFFFFFFFFu ? static_cast<objects::TypeIndex>(ct->type) : objects::kNone;
}

objects::TypeIndex TacticalBattle::team_company_type(objects::ObjectId id) const {
    if (id == objects::kNoObjectId) return objects::kNone;
    const Container* ct = container_of(id);
    if (!ct) return objects::kNone;
    return ct->team && ct->squad_type != 0xFFFFFFFFu ? static_cast<objects::TypeIndex>(ct->squad_type) : objects::kNone;
}

bool TacticalBattle::bt_team(uint32_t company_type, uint32_t first_member, uint32_t& object_type, uint32_t& behavior_type,
                             uint32_t& squad) const {
    const objects::GameObjectTypes& types = catalog_->types();
    object_type = behavior_type = 0xFFFFFFFFu;
    squad = 0;
    if (company_type >= types.size()) return false;
    // 0x2a00b0: the helper runs when the first spawned member's type has Create_Team (+0x67), or always in space.
    if (!space_ && !(first_member < types.size() && types.get(first_member, objects::tags::Create_Team))) return false;
    // Create_Team_Type (+0x1e50 / +0x1e58), else the type named "Team"; neither resolves -> nothing is created.
    const std::string_view name = types.get(company_type, objects::tags::Create_Team_Type);
    objects::TypeIndex tt = objects::kNone;
    if (!ascii_trim(name).empty()) tt = types.resolve_name(ascii_trim(name));
    const bool named = tt != objects::kNone && tt < types.size();
    if (!named) tt = types.resolve_name("Team");
    if (tt == objects::kNone || tt >= types.size()) return false;
    const int32_t k = types.get(company_type, objects::tags::Max_Squad_Size);  // company type +0x1e44, default 10
    squad = k > 0 ? static_cast<uint32_t>(k) : 10u;
    object_type = static_cast<uint32_t>(tt);
    behavior_type = named ? object_type : company_type;  // TEAM behaviour type: the company type without Create_Team_Type
    return true;
}

void TacticalBattle::bt_team_positions(TacticalMode& mode) {
    // A1_READINGS §29.4: each TEAM service (0x405b10) moves the container to the centre of its members' joint bounding box
    // [H]; [M] the members' boxes are taken as equal, so the centre of their positions' box is used. s78n t03 (TACTICAL_
    // COMBAT §5.4.4 item 2): only when the container has no locomotor or its vf +0x230 is false - space squadrons (the
    // FIGHTER_FLYING §4.10 B centre). A land squad container (LandTeamContainer) is never re-centred: its own mover places
    // it (MovementSystem, mv_squad_add). [port] A land squad whose members cannot steer (no mover) keeps this stand-in.
    objects::ObjectStore& st = mode.primary();
    // One pass over the units gives each container its members' box, in units_ order as the per-container scan below
    // takes them, when container ids are unique and no member is a container (then no box reads a position this
    // function writes). Otherwise the scan.
    {
        std::vector<objects::ObjectId>& ids = team_pos_ids_;
        ids.clear();
        for (const Container& c : containers_) ids.push_back(c.id);
        std::sort(ids.begin(), ids.end());
        bool simple = std::adjacent_find(ids.begin(), ids.end()) == ids.end();
        for (size_t i = 0; simple && i < units_.size(); ++i)
            if (std::binary_search(ids.begin(), ids.end(), units_[i].id)) simple = false;
        if (simple) {
            std::vector<TeamBox>& box = team_pos_boxes_;
            box.assign(containers_.size(), TeamBox{});
            for (const Unit& u : units_) {
                if (!u.alive || u.retreated || u.container == 0xFFFFFFFFu) continue;
                TeamBox& b = box[u.container];
                const Vec3 p = st.position(u.h);
                if (!b.any) {
                    b.lo = b.hi = p;
                    b.any = true;
                    continue;
                }
                b.lo = {std::min(b.lo.x, p.x), std::min(b.lo.y, p.y), std::min(b.lo.z, p.z)};
                b.hi = {std::max(b.hi.x, p.x), std::max(b.hi.y, p.y), std::max(b.hi.z, p.z)};
            }
            for (size_t ci = 0; ci < containers_.size(); ++ci) {
                const Container& c = containers_[ci];
                if (!c.team || c.removed || !st.alive(c.h)) continue;
                if (!space_ && movement_ && movement_->has_unit(c.id)) continue;
                const TeamBox& b = box[ci];
                if (b.any) st.set_position(c.h, Vec3{(b.lo.x + b.hi.x) * 0.5f, (b.lo.y + b.hi.y) * 0.5f, (b.lo.z + b.hi.z) * 0.5f});
            }
            return;
        }
    }
    for (const Container& c : containers_) {
        if (!c.team || c.removed || !st.alive(c.h)) continue;
        if (!space_ && movement_ && movement_->has_unit(c.id)) continue;
        bool any = false;
        Vec3 lo{0.0f, 0.0f, 0.0f}, hi{0.0f, 0.0f, 0.0f};
        for (const Unit& u : units_)
            if (u.alive && !u.retreated && u.container != 0xFFFFFFFFu && containers_[u.container].id == c.id) {
                const Vec3 p = st.position(u.h);
                if (!any) {
                    lo = hi = p;
                    any = true;
                    continue;
                }
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
        if (any) st.set_position(c.h, Vec3{(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, (lo.z + hi.z) * 0.5f});
    }
}

void TacticalBattle::combat_team_positions(const objects::ObjectStore& store) {
    // s78n t03 (TACTICAL_COMBAT §5.4.4 item 2.1): TeamTargeting 0x62eeb0 scans and range-tests from the land container's
    // position - the same store position the fog test, the AI threat entry and Bribe's T read.
    combat_->clear_team_positions();
    if (space_) return;
    for (const Container& c : containers_) {
        if (!c.team || c.removed || !store.alive(c.h)) continue;
        const Vec3 p = store.position(c.h);
        combat_->set_team_position(static_cast<uint32_t>(c.id), tactical::Vec3{p.x, p.y, p.z});
    }
}

void TacticalBattle::type_half_extents(uint32_t type, float& hx, float& hy) const {
    // s78n t09 (TACTICAL_COMBAT §5.4.6 item 1, 0x371be0): both Custom_Hard extents > 0 -> Scale_Factor x (X, Y), no model
    // read; else the mode's model (no fallback to another mode's): none -> (0, 0); else per axis the custom value when > 0,
    // else the collision-bound half x / y (ModelClass vf +0x58: avoid_model's bound_h) x Scale_Factor. [port] A named model
    // whose file does not load (no art data) takes per axis the custom value, else 0 (as drop_half_extents).
    hx = hy = 0.0f;
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return;
    const float sc = types.scale_factor(type);
    const float cx = types.get(type, objects::tags::Custom_Hard_XExtent), cy = types.get(type, objects::tags::Custom_Hard_YExtent);
    if (cx > 0.0f && cy > 0.0f) {
        hx = sc * cx;
        hy = sc * cy;
        return;
    }
    if (ascii_trim(types.get(type, space_ ? objects::tags::Space_Model_Name : objects::tags::Land_Model_Name)).empty()) return;
    const tactical::movement::AvoidModel* am = catalog_->avoid_model(type, space_);
    if (!am) {
        hx = cx > 0.0f ? sc * cx : 0.0f;
        hy = cy > 0.0f ? sc * cy : 0.0f;
        return;
    }
    hx = cx > 0.0f ? sc * cx : sc * std::fabs(am->bound_h.x);
    hy = cy > 0.0f ? sc * cy : sc * std::fabs(am->bound_h.y);
}

void TacticalBattle::mv_type_extents(tactical::movement::UnitDesc& d, uint32_t type) const {
    float hx = 0.0f, hy = 0.0f;
    type_half_extents(type, hx, hy);
    d.type_hx = hx;
    d.type_hy = hy;
    if (space_) {
        // #1480 (0x397780 -> 0x373b30 [H]): a space mover's radius - its occupancy disc, the free-spot clearance of
        // 0x59caa0 (x OccupationRadiusCoefficientSpace) - is Scale_Factor x the soft radius, else Space_Obstacle_Radius,
        // else the larger half extent of its space model. The UnitCollisionClass table gave every ship without a soft
        // radius 15, so a ship attacking a capital closed to a "free" spot inside its hull. [port] no radius tag and no
        // model data (no art): the table value stays (retail would read 0).
        mv::SpaceObstacleHooks hooks;
        const BattleCatalog* cat = catalog_;
        hooks.model_half_extents = [cat](uint32_t t, float& x, float& y) { return cat->space_model_half_extents(t, x, y); };
        const float r = mv::space_type_radius(catalog_->types(), type, &hooks);
        if (r > 0.0f) d.radius = r;
        // #1605: a demo's soft occupancy radius can be much smaller than the drawn hull.
        if (space_demo()) {
            if (const mv::AvoidModel* model = cat->avoid_model(type, true)) {
                const float scale = cat->types().scale_factor(type);
                d.type_hx = (model->bound_h.x + std::fabs(model->bound_c.x)) * scale;
                d.type_hy = (model->bound_h.y + std::fabs(model->bound_c.y)) * scale;
            }
        }
    }
    // s78n t26.1 (MOVEMENT §3.2.1 item 3, 0x3986b0(obj, 2)): the type has a DEPLOY unit ability (the droid has none, so it
    // deploys at every stop)
    d.deploy_ability = false;
    for (const ta::AbilityObjectDesc& o : tables_->abilities.objects) {
        if (o.object_type != static_cast<int32_t>(type)) continue;
        for (const ta::UnitAbilityRecord& r : o.unit_abilities) d.deploy_ability = d.deploy_ability || r.type == ta::kDeploy;
        break;
    }
}

void TacticalBattle::unit_half_extents(const Unit& u, float& hx, float& hy) const {
    // s78n t09 (TACTICAL_COMBAT §5.4.6 items 2 / 4, 0x396850 on a non-container): a Deploys walker in Walk state 0x18 / 0x19
    // takes 0x371d20 - the deployed pair when both deployed extents > 0, else 0x371be0 with the x / y replaced only when
    // Custom_Hard_XExtent_Deployed > 0 (the y test reads the x field) - and every other object 0x371be0.
    type_half_extents(u.type, hx, hy);
    deployed_half_extents(u.type, u.id, hx, hy);
}

void TacticalBattle::deployed_half_extents(uint32_t type, objects::ObjectId id, float& hx, float& hy) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size() || !types.get(type, objects::tags::Deploys) || !movement_ || !movement_->has_unit(id)) return;
    const mv::LocoState ds = movement_->deploy_state(id);
    if (ds != mv::LocoState::WalkDeploying && ds != mv::LocoState::WalkDeployed) return;
    const float sc = types.scale_factor(type);
    const float dx = types.get(type, objects::tags::Custom_Hard_XExtent_Deployed);
    const float dy = types.get(type, objects::tags::Custom_Hard_YExtent_Deployed);
    if (dx > 0.0f) {
        hx = sc * dx;
        hy = sc * dy;  // with dy <= 0: 0 (the deployed y is used only together with the deployed x)
    }
}

bool TacticalBattle::squad_joint_slots(const objects::ObjectStore& st, objects::ObjectId container,
                                       std::vector<tactical::abilities::SquadSlot>& slots, float& jiggle, Vec3& facing) const {
    // s78n t09 (TACTICAL_COMBAT §5.4.4 item 1, 0x404450): the container's member array (live members, team index order;
    // null / gone entries skipped), each member's slot (along +0x114, side +0x118) and its 0x396850 half-extents (hx with
    // the along offset, hy with the side offset), the container type's MaxJiggleDistance (+0x16ac) and its facing.
    // s78n review: index lookups only (this runs per fog query, in the parallel candidate filter too) - the movement
    // system's team container test and its (container, team index) member index, the store's id lookup and the units'
    // ascending-id binary search. Only mv_squad_add makes team container movers (removed with the container: unit_gone).
    slots.clear();
    jiggle = 0.0f;
    if (space_ || !movement_ || !movement_->is_land_team_container(container)) return false;
    const objects::ObjectHandle ch = st.find(container);
    if (!st.alive(ch)) return false;
    for (const mv::MovementSystem::LandTeamSlot& e : movement_->land_team(container)) {
        const auto it = std::lower_bound(units_.begin(), units_.end(), e.member, [](const Unit& u, objects::ObjectId v) { return u.id < v; });
        if (it == units_.end() || it->id != e.member || !it->alive || it->retreated) continue;
        tactical::abilities::SquadSlot s;
        s.along = e.slot.x;
        s.side = e.slot.y;
        unit_half_extents(*it, s.hx, s.hy);
        slots.push_back(s);
    }
    const objects::TypeIndex t = st.type(ch);
    if (!slots.empty() && t < catalog_->types().size()) jiggle = catalog_->types().get(t, objects::tags::MaxJiggleDistance);
    facing = st.facing(ch);
    return true;
}

bool TacticalBattle::squad_joint_box(const objects::ObjectStore& st, objects::ObjectId id, float& hx, float& hy) const {
    hx = hy = 0.0f;
    std::vector<tactical::abilities::SquadSlot> slots;
    float jiggle = 0.0f;
    Vec3 facing{1.0f, 0.0f, 0.0f};
    if (!squad_joint_slots(st, id, slots, jiggle, facing)) return false;
    tactical::abilities::squad_joint_half_extents(slots, jiggle, hx, hy);
    return true;
}

void TacticalBattle::bt_landing_points(TacticalMode& mode) {
    // §3.3: reinforcement / capture points keep their map owner (mini 02); nothing reassigns them at battle start. The
    // attacker's landing points are the REINFORCEMENT_POINT objects it owns from the map (store order, sorted by id).
    if (space_) return;
    static const objects::BehaviorTypeId kPoint = objects::behavior_type_id("REINFORCEMENT_POINT");
    if (kPoint == objects::kNoBehavior) return;
    const int32_t attacker = req_.info.attacker;
    if (attacker < 0) return;
    const objects::ObjectStore& st = mode.primary();
    std::vector<objects::ObjectId> mine;
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.active(h) && st.has_behavior(h, kPoint) && st.owner(h) == attacker) mine.push_back(st.id(h));
    if (mine.empty()) {
        // [probe 2026-10-29] the attacker lands on a Neutral (map owner 3) reinforcement point - 3 / 17 units from its
        // start centroid - that it owns at the first frame; every other point stays Neutral. [inferred] the point = the
        // Is_Neutral-owned REINFORCEMENT_POINT nearest the attacker's anchor (Attacker Entry marker, else the fallback),
        // 2-D squared distance, ties -> lower id. [port] also for the port's skirmish invasions.
        objects::ObjectId best = objects::kNoObjectId;
        double best_d = 0.0;
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (!st.active(h) || !st.has_behavior(h, kPoint) || !bt_owner_neutral(st.owner(h))) continue;
            const Vec3 p = st.position(h);
            const double dx = static_cast<double>(p.x) - static_cast<double>(anchor_[1].x);
            const double dy = static_cast<double>(p.y) - static_cast<double>(anchor_[1].y);
            const double dd = dx * dx + dy * dy;
            const objects::ObjectId id = st.id(h);
            if (best == objects::kNoObjectId || dd < best_d || (dd == best_d && id < best)) {
                best = id;
                best_d = dd;
            }
        }
        if (best != objects::kNoObjectId) {
            const objects::ObjectHandle h = mode.primary().find(best);
            if (script_change_owner(mode, h, attacker)) {
                s4_capture_grant(mode, best, attacker);
                mine.push_back(best);
            }
        }
    }
    std::sort(mine.begin(), mine.end());
    bt_landing_ = mine;
    if (!mine.empty()) bt_used_ = true;
}

// ---- map load (REMAINING_GAPS §3.1) ---------------------------------------------------------------------------------

namespace {

enum MarkerKind : uint8_t { kMkOther = 0, kMkStation, kMkOrbital, kMkInBase, kMkOutBase, kMkDefend, kMkAttack, kMkDeathStar };

uint8_t marker_kind(uint32_t crc) {
    static const uint32_t station = name_crc("Space Station Position"), orbital = name_crc("Orbital Special Structure Position"),
                          in_base = name_crc("In Base Special Structure Position"),
                          out_base = name_crc("Out Base Special Structure Position"), defend = name_crc("Defending Forces Position"),
                          attack = name_crc("Attacker Entry Position"), death_star = name_crc("DEATH_STAR_POSITION");
    if (crc == station) return kMkStation;
    if (crc == orbital) return kMkOrbital;
    if (crc == in_base) return kMkInBase;
    if (crc == out_base) return kMkOutBase;
    if (crc == defend) return kMkDefend;
    if (crc == attack) return kMkAttack;
    if (crc == death_star) return kMkDeathStar;
    return kMkOther;
}

// Mini 0x0B of the placement (0x459 object chunk): the base level byte (obj +0x39c); absent = 0.
int32_t placement_base_level(const terrain::ObjectPlacement& pl) {
    const terrain::RawMini* m = terrain::find_mini(pl.placement_raw, 0x0B);
    return (m && !m->data.empty()) ? static_cast<int32_t>(m->data[0]) : 0;
}

// #334 t03 (the pad data pack's load 0x5612d0 [H]): mini 2 of the placement's 0x476/1 pad data, the pre-placed type's name
// CRC (type +0x11c, resolved by 0x407db0); 0 when absent.
uint32_t placement_preplaced_crc(const terrain::ObjectPlacement& pl) {
    uint32_t crc = 0;
    return terrain::raw_u32(pl.pad_raw, 0x02, crc) ? crc : 0u;
}

// bkg3 b0028: mini 0x29 of the placement, the garrison / hangar spawn byte (obj +0x3CB, map load 0x39ce40); -1 when absent.
int32_t placement_garrison_spawn(const terrain::ObjectPlacement& pl) {
    const terrain::RawMini* m = terrain::find_mini(pl.placement_raw, 0x29);
    return (m && !m->data.empty()) ? static_cast<int32_t>(m->data[0]) : -1;
}

// t50: the slot of a skirmish team marker "Team_NN_<what>" (MultiplayerStructureMarker / Marker types of the MP maps): NN as a
// number, -1 when the name has another shape. [M] team NN = skirmish slot NN.
int32_t team_marker_slot(std::string_view name) {
    if (name.size() < 9) return -1;
    static constexpr std::string_view kTeam = "TEAM_";
    if (!ascii_istarts_with(name, kTeam)) return -1;
    if (name[5] < '0' || name[5] > '9' || name[6] < '0' || name[6] > '9' || name[7] != '_') return -1;
    return (name[5] - '0') * 10 + (name[6] - '0');
}

// Facing of a map placement: its yaw rotates the model as authored, whose nose is model -Y (ALO convention), so the
// facing is Rz(yaw) x (0, -1, 0) (render::object_transform of it equals the placement transform).
Vec3 yaw_facing(float yaw_deg) {
    float s = 0.0f, c = 1.0f;
    dmath::sincos(yaw_deg * (dmath::kPiF / 180.0f), s, c);
    return {s, -c, 0.0f};
}

// Map_Load_Spawn_Table: {type, weight} pairs -> {type, cumulative weight} (24-byte entries, type +0x20b0). Unresolved
// names are skipped [M].
std::vector<std::pair<objects::TypeIndex, float>> spawn_table(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    std::vector<std::pair<objects::TypeIndex, float>> out;
    const std::span<const std::string_view> list = types.get(t, objects::tags::Map_Load_Spawn_Table);
    float cum = 0.0f;
    for (size_t i = 0; i + 1 < list.size(); i += 2) {
        const objects::TypeIndex x = types.resolve_name(ascii_trim(list[i]));
        const float w = std::strtof(std::string(ascii_trim(list[i + 1])).c_str(), nullptr);
        if (x == objects::kNone || x >= types.size()) continue;
        cum = cum + w;
        out.emplace_back(x, cum);
    }
    return out;
}

}  // namespace

std::vector<std::pair<bool, Vec3>> TacticalBattle::bt_start_markers() const {
    std::vector<std::pair<bool, Vec3>> out;
    for (const MapMarker& m : bt_markers_)
        if (m.kind == kMkDefend || m.kind == kMkAttack) out.emplace_back(m.kind == kMkDefend, m.pos);
    return out;
}

std::optional<TacticalBattle::MapUnitAiStamps> TacticalBattle::take_unit_ai_stamps(objects::ObjectId id) {
    const auto it = std::lower_bound(map_unit_ai_stamps_.begin(), map_unit_ai_stamps_.end(), id,
                                     [](const MapUnitAiStamps& e, objects::ObjectId v) { return e.id < v; });
    if (it == map_unit_ai_stamps_.end() || it->id != id) return std::nullopt;
    const MapUnitAiStamps out = *it;
    map_unit_ai_stamps_.erase(it);
    return out;
}

namespace {

// #1344 retail's normal table 0x231e70 [H] (TacticalBattle::ttm_normal_z): the Halton radical inverse of 0x241830 (float
// digits over a float denominator), entries 0..254 from index 0, entry 255 straight up.
const std::array<std::array<float, 3>, 256>& ttm_normal_table() {
    static const std::array<std::array<float, 3>, 256> table = [] {
        const auto halton = [](uint32_t index, uint32_t base) {
            float sum = 0.0f, denom = static_cast<float>(base);
            for (uint32_t i = index; i != 0;) {
                const uint32_t digit = i % base;
                i /= base;
                sum = sum + static_cast<float>(digit) / denom;
                denom = denom * static_cast<float>(base);
            }
            return sum;
        };
        std::array<std::array<float, 3>, 256> t{};
        for (uint32_t k = 0; k < 255; ++k) {
            const float u = halton(k, 2), v = halton(k, 3);
            const float a = u * 6.2831855f;
            const float r = std::sqrt(1.0f - v);
            t[k] = {r * dmath::cos(a), r * dmath::sin(a), std::sqrt(v)};
        }
        t[255] = {0.0f, 0.0f, 1.0f};
        return t;
    }();
    return table;
}

// #1344 0x1341e0's point -> grid index [H]: cvttss2si, minus 1 when negative and inexact (floor); 0x80000000 (out of int
// range, NaN) is kept, then the clamp to [0, n - 1].
int32_t ttm_grid_index(float f, int32_t n) {
    int32_t g = INT32_MIN;
    if (f > -2147483648.0f && f < 2147483648.0f) g = static_cast<int32_t>(std::floor(f));
    return g < 0 ? 0 : (g > n - 1 ? n - 1 : g);
}

}  // namespace

float TacticalBattle::ttm_normal_z(const terrain::Terrain& t, int32_t x, int32_t y) {
    // 0x135b80 [H], the float operations in retail's order (s = terrain +0x9c, 20; H = raw height x +0xa4).
    const float s = terrain::kVertexSpacing;
    const auto h = [&t](int32_t cx, int32_t cy) { return t.height_at(cx, cy); };
    const auto span = [s](int32_t hi, int32_t lo) {
        const float d = static_cast<float>(hi) * s - static_cast<float>(lo) * s;
        return d + d;
    };
    const float a = span(y, y - 1), b = span(x + 1, x - 1), c = span(x, x - 1), d = span(y + 1, y - 1);
    float gx = h(x + 1, y) - h(x + 1, y - 1);
    gx = gx + gx + (h(x + 1, y - 1) - h(x - 1, y - 1));
    gx = gx + (h(x + 1, y + 1) - h(x - 1, y + 1));
    float gy = h(x, y + 1) - h(x - 1, y + 1);
    gy = gy + gy + (h(x - 1, y + 1) - h(x - 1, y - 1));
    gy = gy + (h(x + 1, y + 1) - h(x + 1, y - 1));
    std::array<float, 3> n{gy * a - d * gx, c * gx - gy * b, d * b - c * a};
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);  // 0x139800
    if (0.0f < len) {
        const float inv = 1.0f / len;
        n = {n[0] * inv, n[1] * inv, n[2] * inv};
    }
    // 0x231de0: the largest dot product, the first on ties.
    const auto& table = ttm_normal_table();
    uint32_t best = 0;
    float best_dot = -3.4028235e+38f;
    for (uint32_t k = 0; k < 256; ++k) {
        const float dot = n[0] * table[k][0] + n[1] * table[k][1] + n[2] * table[k][2];
        if (dot > best_dot) {
            best_dot = dot;
            best = k;
        }
    }
    return table[best][2];
}

uint32_t TacticalBattle::ttm_stamp(terrain::Terrain* t, const TtmRect& r, SimRng& rng, int32_t resurface_rand, float tolerance,
                                   uint8_t material, bool enabled) {
    const size_t cells = t ? static_cast<size_t>(t->width) * t->height : 0;
    const bool grid = t && t->width > 0 && t->height > 0 && t->heights.size() == cells && t->material.size() == cells;
    const int32_t w = grid ? static_cast<int32_t>(t->width) : 0, hgt = grid ? static_cast<int32_t>(t->height) : 0;
    const float inv = 1.0f / terrain::kVertexSpacing;  // terrain +0xa0 (0x132000)
    uint32_t steps = 0;
    if (!(0.0f <= r.x_extent)) return 0;
    for (float i = 0.0f; i <= r.x_extent; i = i + 10.0f)
        for (float j = 0.0f; 0.0f <= r.y_extent && j <= r.y_extent; j = j + 10.0f) {
            ++steps;
            if (ttm_cell_draw(rng, resurface_rand) <= 1 || !enabled || !grid) continue;
            const float lx = i + r.x0, ly = j + r.y0;
            const int32_t gx = ttm_grid_index(((lx * r.cos_a - ly * r.sin_a) + r.cx) * inv, w);
            const int32_t gy = ttm_grid_index(inv * ((ly * r.cos_a + lx * r.sin_a) + r.cy), hgt);
            if (!ttm_flat_enough(ttm_normal_z(*t, gx, gy), tolerance)) continue;
            t->material[static_cast<size_t>(gy) * t->width + static_cast<size_t>(gx)] = material;
        }
    return steps;
}

void TacticalBattle::bt_ttm_stamp(const objects::ObjectStore& st, objects::ObjectHandle h, objects::BehaviorTypeId id, SimRng& rng) {
    // #498: TerrainTextureModificationBehaviorClass vf10 (0x624310 [H]) after the base initialise: the texture stamp 0x1341e0
    // walks its rectangle in 10-unit steps (x, then y, both from 0 to the extent inclusive, float accumulation) and makes
    // one synced Get_Int(1, N) per cell (0x1ffb40), N = GameConstants Terrain_Resurface_Rand (#734 [H]; ttm_cell_draw).
    // The values pick the repainted cells (#1344 ttm_stamp); the trace's runs (196 = 14 x 14, 225 = 15 x 15) show one LCG step per cell with
    // FoC's N = 2.
    static const objects::BehaviorTypeId kTtm = objects::behavior_type_id("TERRAIN_TEXTURE_MODIFICATION");
    if (id != kTtm || kTtm == objects::kNoBehavior || !catalog_) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = st.type(h);
    if (t >= types.size()) return;
    const int32_t resurface_rand = catalog_->terrain_resurface_rand();
    // #1344 the repaint (ttm_stamp): the battle's own terrain copy (map_.terrain; the game host hands it to the renderer
    // before the first upload), FoC Tolerance .03, the type's material byte and Terrain_Texture_Modifier_Square (+0xda).
    // ledger: consumes GameConstants.Terrain_Resurface_Tolerance
    const float tolerance = catalog_->terrain_resurface_tolerance();
    const auto material_byte = static_cast<uint8_t>(types.get(t, objects::tags::Terrain_Texture_Modifier_Material));
    const bool enabled = types.get(t, objects::tags::Terrain_Texture_Modifier_Square);
    terrain::Terrain* grid = map_.terrain.present ? &map_.terrain : nullptr;
    const auto stamp = [&](const TtmRect& r) {
        map_stats_.ttm_draws += ttm_stamp(grid, r, rng, resurface_rand, tolerance, material_byte, enabled);
    };
    // The own stamp: (width + 80) x (height + 80), the obstacle size getters 0x372d80 / 0x372ce0 [H]: Obstacle_Width /
    // _Height; a zero one is 2 x |the land model's box half extent| x Scale_Factor - width from the box's +0x10 (half y),
    // height from +0xc (half x). The box is ModelClass vf +0x58 (0x264920 -> the render object's cached box 0x12dc60:
    // centre, half extents; half 1 without a render object), 0 without a model. [M] its contents are the port's
    // collision-mesh box (avoid_model bound_c / bound_h, as space_avoid): on _MP_LAND_ENDOR it gives retail's runs exactly
    // (W_Pedistal 196, EB_TLTower 225), the render-geometry box (model_half_extents) does not (210, 288). No
    // Obstacle_Proxy_Type here (the getters read the object's own type).
    float w = types.get(t, objects::tags::Obstacle_Width), hgt = types.get(t, objects::tags::Obstacle_Height);
    if (w == 0.0f || hgt == 0.0f) {
        const mv::AvoidModel* model = catalog_->avoid_model(static_cast<uint32_t>(t), false);
        const float scale = types.scale_factor(t);
        if (w == 0.0f) w = model ? 2.0f * std::fabs(model->bound_h.y) * scale : 0.0f;
        if (hgt == 0.0f) hgt = model ? 2.0f * std::fabs(model->bound_h.x) * scale : 0.0f;
    }
    // #1344 the start: Obstacle_X_Offset / _Y_Offset - 40 (0x372e20 / 0x372ec0 [H]); a zero one is -|box half y| x
    // Scale_Factor (X) / -|box half x| x Scale_Factor (Y), the same box halves as the zero width / height (0 without a
    // model). The angle: the object's yaw (+0x8c x 0.017453292 [H]); the port keeps it as the facing (sin yaw, -cos yaw)
    // of the placement's yaw (yaw_facing), so cos = -facing.y and sin = facing.x.
    float xo = types.get(t, objects::tags::Obstacle_X_Offset), yo = types.get(t, objects::tags::Obstacle_Y_Offset);
    if (xo == 0.0f || yo == 0.0f) {
        const mv::AvoidModel* model = catalog_->avoid_model(static_cast<uint32_t>(t), false);
        const float scale = types.scale_factor(t);
        if (xo == 0.0f) xo = model ? -std::fabs(model->bound_h.y) * scale : 0.0f;
        if (yo == 0.0f) yo = model ? -std::fabs(model->bound_h.x) * scale : 0.0f;
    }
    const Vec3 p = st.position(h), face = st.facing(h);
    TtmRect own;
    own.cx = p.x;
    own.cy = p.y;
    own.cos_a = -face.y;
    own.sin_a = face.x;
    own.x0 = xo - 40.0f;
    own.y0 = yo - 40.0f;
    own.x_extent = w + 80.0f;
    own.y_extent = hgt + 80.0f;
    stamp(own);
    // The join stamps (Terrain_Texture_Modifier_Join_Distance > 0 [H]): every object with the behaviour within the join
    // distance (the query 0x2a9ff0; [M] its radius test taken as the XY distance <= join and its order as the store's - the
    // count is retail's, the order picks which steps repaint) of the same Terrain_Texture_Modifier_Material: one stamp centred between the two, max(|dx|, 60) x
    // max(|dy|, 60). The object itself is not in the store lists yet, so only earlier ones are found.
    const float join = types.get(t, objects::tags::Terrain_Texture_Modifier_Join_Distance);
    if (!(join > 0.0f)) return;
    const int32_t material = types.get(t, objects::tags::Terrain_Texture_Modifier_Material);
    for (const objects::ObjectHandle o : st.all_objects()) {
        if (!st.alive(o) || o == h || !st.has_behavior(o, kTtm)) continue;
        const objects::TypeIndex ot = st.type(o);
        if (ot >= types.size() || types.get(ot, objects::tags::Terrain_Texture_Modifier_Material) != material) continue;
        const Vec3 q = st.position(o);
        const float dx = q.x - p.x, dy = q.y - p.y;
        if (dx * dx + dy * dy > join * join) continue;
        TtmRect js;  // angle 0, centred between the two, start -extent / 2 (0x624310 [H])
        js.cx = p.x + dx * 0.5f;
        js.cy = dy * 0.5f + p.y;
        js.x_extent = std::max(std::fabs(dx), 60.0f);
        js.y_extent = std::max(std::fabs(dy), 60.0f);
        js.x0 = js.x_extent * -0.5f;
        js.y0 = js.y_extent * -0.5f;
        stamp(js);
    }
}

uint32_t TacticalBattle::bt_ground_special_weapons(TacticalMode& mode) {
    // Retail creates every qualifying structure's weapon and the registration 0x35c520 silently removes a second one of the
    // same (player, Special_Weapon_Index), adding 1 to the first one's pack counter (+0x20). #487 [H]: the counter divides
    // the first weapon's recharge at each fire (0x373630, SpecialWeaponSystem::add_duplicate). [port] The duplicate is
    // not created (no object id used). The weapon has no galactic link, no
    // population share and no battle participant (not victory relevant, never a valid target); #87: it dies at its owner's
    // space retreat end (vf11 0x5335f0, complete_retreat).
    if (!space_ || cfg_.skirmish || !galaxy_ || !catalog_) return 0;
    const uint32_t pi = req_.info.planet;
    if (pi >= galaxy_->planets().size()) return 0;
    const int32_t owner = galaxy_->planets()[pi].owner;
    if (owner < 0) return 0;
    const objects::ObjectStore& gs = galaxy_->store();
    const objects::GameObjectTypes& types = catalog_->types();
    static const objects::BehaviorTypeId kOrbital = objects::behavior_type_id("DUMMY_ORBITAL_STRUCTURE");
    static const objects::BehaviorTypeId kSource = objects::behavior_type_id("DUMMY_SPECIAL_WEAPON_SOURCE");
    // Position: the first DUMMY_SPECIAL_WEAPON_SOURCE object of the mode (store order), else the origin.
    Vec3 pos{0.0f, 0.0f, 0.0f}, face{1.0f, 0.0f, 0.0f};
    {
        const objects::ObjectStore& st = mode.primary();
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && kSource != objects::kNoBehavior && st.has_behavior(h, kSource)) {
                pos = st.position(h);
                face = st.facing(h);
                break;
            }
    }
    struct Placed {
        int32_t index;              // Special_Weapon_Index
        objects::ObjectId weapon;   // its weapon (kNoObjectId: the spawn failed)
    };
    std::vector<Placed> placed;  // the owner's placed slots
    uint32_t n = 0;
    for (const objects::ObjectHandle g : galaxy_->planets()[pi].structures) {
        if (!gs.alive(g)) continue;
        const objects::TypeIndex t = gs.type(g);
        if (t >= types.size() || !types.get(t, objects::tags::Is_Special_Weapon_In_Space)) continue;
        if (kOrbital != objects::kNoBehavior && types.has_behavior(t, objects::BehaviorSet::Union, kOrbital)) continue;
        const int32_t idx = types.get(t, objects::tags::Special_Weapon_Index);
        // limit: retail TRL2_A_RE_ANSWERS Q1.2 (0x35c520, three special-weapon slots per player [H])
        constexpr int32_t kWeaponSlots = 3;
        const bool slot = idx >= 0 && idx < kWeaponSlots;
        if (slot) {
            const auto it = std::find_if(placed.begin(), placed.end(), [idx](const Placed& e) { return e.index == idx; });
            if (it != placed.end()) {  // #487: a duplicate of a placed weapon adds to its counter
                if (it->weapon != objects::kNoObjectId) (void)l1_sw_.add_duplicate(it->weapon);
                continue;
            }
        }
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = face;
        const objects::ObjectHandle h = script_spawn_effect(mode, sp);
        if (slot) placed.push_back({idx, h ? mode.primary().id(h) : objects::kNoObjectId});
        if (h) {
            ++n;
            bt_used_ = true;
        }
    }
    return n;
}

uint32_t TacticalBattle::bt_standalone_space_weapons(TacticalMode& mode) {
    if (!space_ || !skirmish_map() || !galaxy_ || !catalog_) return 0;
    const objects::GameObjectTypes& types = catalog_->types();
    static const objects::BehaviorTypeId kSource = objects::behavior_type_id("DUMMY_SPECIAL_WEAPON_SOURCE");
    Vec3 pos{0.0f, 0.0f, 0.0f}, face{1.0f, 0.0f, 0.0f};  // "Map Origin" without a source object
    {
        const objects::ObjectStore& st = mode.primary();
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && kSource != objects::kNoBehavior && st.has_behavior(h, kSource)) {
                pos = st.position(h);
                face = st.facing(h);
                break;
            }
    }
    const auto& ps = galaxy_->players();
    const auto& fs = galaxy_->rules().factions;
    uint32_t n = 0;
    // [port] the slot players; retail walks every player whose faction Is_Playable (a skirmish has no others [M]).
    for (int32_t s = 0; s < skirmish_slot_count(); ++s) {
        const int32_t p = skirmish_slot_player(s);
        if (p < 0 || static_cast<size_t>(p) >= ps.size() || !vm_player_playable(p)) continue;
        const uint32_t f = ps[static_cast<size_t>(p)].faction;
        if (f >= fs.size()) continue;
        // ledger: consumes Faction.Standalone_Space_Maps_Special_Weapon_A
        // ledger: consumes Faction.Standalone_Space_Maps_Special_Weapon_B
        for (const char* tag : {"Standalone_Space_Maps_Special_Weapon_A", "Standalone_Space_Maps_Special_Weapon_B"}) {
            const std::string_view name = data::trim(fs[f].xml_text(tag));
            if (name.empty()) continue;
            const objects::TypeIndex t = types.resolve_name(name);
            if (t >= types.size() || types.get(t, objects::tags::Special_Weapon_Index) < 0) continue;
            objects::SpawnParams sp;
            sp.type = t;
            sp.owner = p;
            sp.position = pos;
            sp.facing = face;
            if (script_spawn_effect(mode, sp)) {
                ++n;
                bt_used_ = true;
            }
        }
    }
    return n;
}

bool TacticalBattle::bt_attacker_entry(Vec3& pos, Vec3& facing) const {
    for (const MapMarker& m : bt_markers_)
        if (m.kind == kMkAttack) {
            pos = m.pos;
            facing = m.facing;
            return true;
        }
    return false;
}

bool TacticalBattle::bt_retreat_marker_facing(Vec3& facing) const {
    // 0x533220 (TRL2_A_RE_ANSWERS Q4.1 [H]): the first ATTACKER ENTRY POSITION marker, else the last marker the query examined.
    if (bt_markers_.empty()) return false;
    facing = bt_markers_.back().facing;
    for (const MapMarker& m : bt_markers_)
        if (m.kind == kMkAttack) {
            facing = m.facing;
            break;
        }
    return true;
}

bool TacticalBattle::bt_owner_valid(int32_t owner) const {
    return owner >= 0 && static_cast<size_t>(owner) < galaxy_->players().size() && static_cast<uint32_t>(owner) < bt_players_;
}

bool TacticalBattle::bt_owner_neutral(int32_t owner) const {
    if (owner < 0 || static_cast<size_t>(owner) >= galaxy_->players().size()) return false;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(owner)].faction;
    return f < galaxy_->rules().factions.size() && galaxy_->rules().factions[f].is_neutral;
}

int32_t TacticalBattle::bt_relation(int32_t p, int32_t q) const {
    // S7 t30 (TACTICAL_COMBAT §2.10) [H]. Players without a galactic player: enemies of everyone else (the old default).
    const auto& ps = galaxy_->players();
    if (p < 0 || q < 0 || static_cast<size_t>(p) >= ps.size() || static_cast<size_t>(q) >= ps.size()) return p == q ? 0 : 1;
    const auto& fs = galaxy_->rules().factions;
    const uint32_t fp = ps[static_cast<size_t>(p)].faction, fq = ps[static_cast<size_t>(q)].faction;
    const bool np = bt_owner_neutral(p), nq = bt_owner_neutral(q);
    if (cfg_.skirmish) {  // 0x297300: every pair overwritten, the XML lists ignored
        if (np) return 2;  // its own entry too
        if (p == q) return 0;
        if (nq) return 2;
        // skm2 t02 (TACTICAL_COMBAT §2.10, 0x295cf0 -> 0x297470 [M]): in a team game (BattleConfig::skirmish_team_game) allies
        // are the same team id (-1 = no team); the faction is not used. Players without a slot (Hostile, Pirates, ...) have no team.
        if (!cfg_.skirmish_slots.empty() && cfg_.skirmish_team_game) {
            const int32_t tp = skirmish_team(p), tq = skirmish_team(q);
            return tp >= 0 && tp == tq ? 0 : 1;
        }
        return fp == fq ? 0 : 1;
    }
    // Campaign (Create_Default_Players 0x294360). [port] once a script wrote the galactic table (Make_Ally / Make_Enemy),
    // it is the source: enemy there = enemy here, anything else 0 / 2.
    if (p == q) return 0;
    if (!galaxy_->diplomacy_state_default()) {
        const galactic::Relation r = galaxy_->relation(p, q);
        if (r == galactic::Relation::Enemy) return 1;
        return r == galactic::Relation::Neutral ? 2 : 0;
    }
    if (np || nq) return 2;
    if (fp == fq) return 0;
    if (fp >= fs.size() || fq >= fs.size()) return 1;
    // [port] a faction with neither list stays an enemy of every other non-neutral faction (the old default): only the
    // synthetic test data has such factions; every shipped non-neutral faction lists its Enemies.
    if (fs[fp].allies.empty() && fs[fp].enemies.empty()) return 1;
    const std::string& gname = fs[fq].name;
    int32_t v = 2;  // the constructor's value ("undefined feelings")
    for (const std::string& n : fs[fp].allies)
        if (ascii_iequals(n, gname)) v = 0;
    for (const std::string& n : fs[fp].enemies)  // Enemies wins over Allies
        if (ascii_iequals(n, gname)) v = 1;
    return v;
}

int32_t TacticalBattle::bt_map_owner(uint32_t raw) const {
    // [probe 2026-10-29] (tools/probe_mod/s10_map_owners): a .ted owner (mini 02) is a faction index (FactionFiles order)
    // resolved to that faction's player; a native faction without a player belongs to the Hostile player (Hutts props
    // -> Hostile in skirmish). [inferred] "native" = a faction neither Is_Playable nor Is_Neutral; the Hostile player =
    // the first player of GalacticRules::native_owner_faction (by data; FoC: Hostile). Anything else without a
    // player: -1 (dropped as an unknown id).
    // #685 row 3: the skirmish list now holds a player per Create_Player_In_Multiplayer_Games faction (Pirates, Sarlacc,
    // Hutts too), but the same probe shows the raw-7 (Hutts) PYNGANI_SPAWN_HOUSE owned by the Hostile player (id 6, Find_Player
    // ("Hostile")) with a Hutts player present (id 8 on its 4-entry lobby) [M]. [port] So a native faction's object goes to
    // the Hostile player first in a skirmish (cfg_.skirmish), its own player only when there is no Hostile player: the
    // owners are those before #685. A campaign keeps the faction's own player first.
    const auto& ps = galaxy_->players();
    const auto& fs = galaxy_->rules().factions;
    const bool native_raw = cfg_.skirmish && raw < fs.size() && !fs[raw].is_playable && !fs[raw].is_neutral;
    const uint32_t native = galaxy_->rules().native_owner_faction();
    for (size_t p = 0; native_raw && native != galactic::kNoIndex && p < ps.size(); ++p)
        if (ps[p].faction == native) return static_cast<int32_t>(p);
    for (size_t p = 0; p < ps.size(); ++p)
        if (ps[p].faction == raw) return static_cast<int32_t>(p);
    if (raw >= fs.size() || fs[raw].is_playable || fs[raw].is_neutral) return -1;
    for (size_t p = 0; native != galactic::kNoIndex && p < ps.size(); ++p)
        if (ps[p].faction == native) return static_cast<int32_t>(p);
    return -1;
}

void TacticalBattle::bt_map_prepass() {
    // §3.1 items 2-4, in map object order (no draws): an object whose base level (mini 0x0B) exceeds the battle's base
    // level (D +0x130 land / +0x148 space) is destroyed; an unknown owner id is destroyed ("An object was saved with a
    // Player ID that no longer exists!"); the branched-map discard (single player, defender given, type
    // Is_Branched_Map_Discardable) keeps only owner = defender, Loads_When_Faction_Present and owner = attacker, an owner
    // faction without Can_Control_Planets, an Is_Marker type, or a type with MARKER in <Behavior> (#70 t02 [H]: 0x2b0a20
    // calls 0x370320(type, 0x11, -1) at 0x2b0c85 / 0x2b0ceb; set -1 -> 4, BehaviorSet::Generic); a linked battle (the [M]
    // global 0x140b155d8 != -1, [port] = BattleRequest::linked) also keeps owner = attacker (Kessel UM01's jailed
    // UMP_TYBER_ZANN). The dropped placements leave map_ (no grid stamp, no spawn). The kept placements' selectable / mobile
    // types and every Map_Load_Spawn_Table entry join the battle tables.
    const objects::GameObjectTypes& types = catalog_->types();
    const TypeCrcIndex& index = catalog_->type_crc_index();
    const int32_t base = req_.base_level, def = req_.info.defender, att = req_.info.attacker;
    auto can_control = [this](int32_t o) {
        const uint32_t f = galaxy_->players()[static_cast<size_t>(o)].faction;
        return f < galaxy_->rules().factions.size() && galaxy_->rules().factions[f].can_control_planets;
    };
    map_stats_ = {};
    map_stats_.placements = static_cast<uint32_t>(map_.objects.size());
    std::vector<terrain::ObjectPlacement> kept;
    kept.reserve(map_.objects.size());
    std::vector<uint8_t> swapped;  // bkg3 b0028: parallel to kept, 1 = made by the team-marker swap
    swapped.reserve(map_.objects.size());
    const size_t before = types_used_.size();
    auto use = [this](uint32_t t) {
        if (std::find(types_used_.begin(), types_used_.end(), t) == types_used_.end()) types_used_.push_back(t);
    };
    auto combat_candidate = [&types, this](objects::TypeIndex t) {
        return (types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Locomotor) ||
                types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Selectable)) &&
               rules_->type(static_cast<uint32_t>(t)).members.empty();
    };
    // a company placed on the map (or picked by its spawn table) is expanded by bt_map_load: its members, the company
    // type and its TEAM types join the tables.
    std::vector<uint32_t> company_types;
    auto use_type = [&](objects::TypeIndex t) {
        if (t == objects::kNone || t >= types.size()) return;
        if (static_cast<uint32_t>(t) < rules_->types.size() && !rules_->type(static_cast<uint32_t>(t)).members.empty()) {
            company_types.clear();
            bt_company_types(static_cast<uint32_t>(t), company_types);
            for (const uint32_t x : company_types) use(x);
        } else if (combat_candidate(t)) {
            use(static_cast<uint32_t>(t));
        }
    };
    // t50: land skirmish team markers ("Team_NN_Command Center", "_Barracks", "_BuildPads_Position", "_Reinforcement_Point_Plus2_Cap",
    // ...): the marker stands for the pad (or point) of slot NN's faction, i.e. the Marker_For_Specific_Object_Type entry whose
    // Affiliation names that faction. [M] the retail skirmish setup creates these at game start; the rule is read from the
    // marker data (MULTIPLAYER_STRUCTURE_MARKERS.XML), the slot -> player map is skirmish_slot_player. The pad takes the marker's place.
    const auto& type_crcs = types.raw().types().name_crc;
    auto team_pad = [&](const terrain::ObjectPlacement& marker, objects::TypeIndex mt, terrain::ObjectPlacement& out) -> bool {
        const int32_t slot = team_marker_slot(types.name(mt));
        // skm2 t02 (BKG3_RE_ANSWERS Q3.1, 0x295cf0): with slot teams, the marker's number is a team: the first slot player of
        // that team takes it (a team's other slots get none).
        int32_t player = -1;
        if (slot >= 0 && !cfg_.skirmish_slots.empty()) {
            for (int32_t s = 0; s < skirmish_slot_count() && player < 0; ++s)
                if (const int32_t ps = skirmish_slot_player(s); ps >= 0 && skirmish_team(ps) == slot) player = ps;
        } else if (slot >= 0) {
            player = skirmish_slot_player(slot);
        }
        if (player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return false;
        const uint32_t f = galaxy_->players()[static_cast<size_t>(player)].faction;
        if (f >= galaxy_->rules().factions.size()) return false;
        const std::string& faction = galaxy_->rules().factions[f].name;
        for (const std::string_view tok : types.get(mt, objects::tags::Marker_For_Specific_Object_Type)) {
            const objects::TypeIndex x = types.resolve_name(ascii_trim(tok));
            if (x == objects::kNone || x >= types.size() || x >= type_crcs.size()) continue;
            for (const std::string_view a : types.get(x, objects::tags::Affiliation))
                if (iequal_trim(a, faction)) {
                    out = marker;
                    out.type_crc = type_crcs[x];
                    out.owner = static_cast<uint32_t>(player);
                    return true;
                }
        }
        return false;
    };
    for (terrain::ObjectPlacement& pl : map_.objects) {
        if (placement_base_level(pl) > base) {
            ++map_stats_.base_level_drops;
            continue;
        }
        if (skirmish_land() || skirmish_map()) {  // t50: the team marker is replaced by its pad (the marker is not kept: it would block the pad)
            const objects::TypeIndex mt = index.find(pl.type_crc);
            terrain::ObjectPlacement pad;
            if (mt != objects::kNone && mt < types.size() && team_pad(pl, mt, pad)) {
                const objects::TypeIndex et = index.find(pad.type_crc);
                if (et != objects::kNone && et < types.size()) {
                    use_type(et);
                    for (const auto& [x, w] : spawn_table(types, et)) use_type(x);
                }
                kept.push_back(std::move(pad));
                swapped.push_back(1);
                continue;
            }
        }
        const int32_t o = bt_map_owner(pl.owner);  // [probe 2026-10-29] faction index -> player
        if (!bt_owner_valid(o)) {
            ++map_stats_.owner_drops;
            continue;
        }
        pl.owner = static_cast<uint32_t>(o);  // map_ owners are player ids from here on (bt_map_load, markers)
        const objects::TypeIndex t = index.find(pl.type_crc);
        if (t != objects::kNone && t < types.size()) {
            if (def >= 0 && !cfg_.map_battle && types.get(t, objects::tags::Is_Branched_Map_Discardable)) {
                const bool keep = o == def || ((req_.linked || types.get(t, objects::tags::Loads_When_Faction_Present)) && o == att) ||
                                  !can_control(o) || types.get(t, objects::tags::Is_Marker) ||
                                  types.has_behavior(t, objects::BehaviorSet::Generic, objects::beh::Marker);
                if (!keep) {
                    ++map_stats_.discards;
                    continue;
                }
            }
            use_type(t);
            for (const auto& [x, w] : spawn_table(types, t)) use_type(x);
            // #334 t03: a campaign pad's pre-placed type (bt_pad_restore builds it) and its finished type
            if (const uint32_t pc = placement_preplaced_crc(pl); pc != 0 && !cfg_.skirmish) {
                const objects::TypeIndex u = index.find(pc);
                if (u != objects::kNone && u < types.size())
                    use_type(uc_behavior() != objects::kNoBehavior && types.has_behavior(u, objects::BehaviorSet::Union, uc_behavior())
                                 ? types.resolve_name(types.get(u, objects::tags::Tactical_Buildable_Constructed))
                                 : u);
            }
        }
        kept.push_back(std::move(pl));
        swapped.push_back(0);
    }
    map_.objects = std::move(kept);
    bt_team_swap_ = std::move(swapped);
    // map1 t07 (REMAINING_GAPS §3.2 steps 1 / 6 / 7): the picked starbase type and the start units' Space_Escort_Unit_Types.
    bt_pick_starbase();
    if (space_)
        for (const Participant& p : parts_) {
            if (p.reserve || p.starbase || p.structure || p.built || p.type >= types.size()) continue;
            for (const objects::TypeIndex x : types.get_type_refs(static_cast<objects::TypeIndex>(p.type), objects::tags::Space_Escort_Unit_Types)) {
                company_types.clear();
                if (x != objects::kNone && x < types.size()) bt_company_types(static_cast<uint32_t>(x), company_types);
                for (const uint32_t y : company_types) use(y);
            }
        }
    if (types_used_.size() != before) tables_extend();
}

void TacticalBattle::bt_map_load(TacticalMode& mode, SimRng& rng) {
    map_preplaced_.clear();
    map_hints_.clear();
    map_marker_names_.clear();
    map_poses_.clear();
    map_unit_ai_stamps_.clear();
    bt_spawn_map_placements(mode, rng, false);
}

SimAnimation* TacticalBattle::bt_map_models() {
#ifdef ALAMO_SIM_HAVE_ANIM
    if (anim_) return anim_;
    if (clone_models_) return clone_models_;
    if (!catalog_->files()) return nullptr;
    if (!own_clone_models_) own_clone_models_ = std::make_unique<SimAnimation>(catalog_->types(), *catalog_->files());
    return own_clone_models_.get();
#else
    return nullptr;
#endif
}

std::vector<objects::TypeIndex> TacticalBattle::bt_map_model_types() const {
    const objects::GameObjectTypes& types = catalog_->types();
    const TypeCrcIndex& index = catalog_->type_crc_index();
    std::vector<objects::TypeIndex> out;
    // bit 1: pushed to `out`; bit 2: spawn_table(types, t) expanded (a type seen first as a spawn target may also
    // appear as a direct placement later).
    std::vector<uint8_t> seen(types.size(), 0);
    for (const terrain::ObjectPlacement& pl : map_.objects) {
        const objects::TypeIndex t = index.find(pl.type_crc);
        if (t == objects::kNone || t >= types.size() || (seen[t] & 2u)) continue;
        if (!(seen[t] & 1u)) out.push_back(t);
        seen[t] |= 3u;
        for (const auto& [x, w] : spawn_table(types, t)) {
            if (x < types.size() && !(seen[x] & 1u)) {
                seen[x] |= 1u;
                out.push_back(x);
            }
        }
    }
    return out;
}

void TacticalBattle::bt_spawn_team_swaps(TacticalMode& mode, SimRng& rng) {
    if (!(skirmish_land() || skirmish_map())) return;
    bt_spawn_map_placements(mode, rng, true);
}

void TacticalBattle::bt_spawn_map_placements(TacticalMode& mode, SimRng& rng, bool team_swaps) {
    // §3.1 in map object order. Map_Load_Spawn_Table (skipped when 0x140b15490 is set [port: never]): one synced float(0, 1)
    // r1; a spawn only when r1 >= 1 - W (W = the last cumulative weight); then r2 = synced float(0, W) [M upper bound], the
    // first cumulative >= r2; owner = the first player whose faction is in the chosen type's Affiliation, else the
    // marker's owner; the placeholder is removed. Spawned objects:
    //   * CAPTURE_POINT / garrison structures without a locomotor: S4 placement with the map owner (§3.3); the selectable
    //     ones are also third-party battle combat units of that owner (any owner, Is_Neutral included);
    //   * selectable / mobile objects (map units, turrets, base layouts): battle combat units (map participants; a third
    //     party when owned by neither side). #334 t01: an Is_Neutral owner's too [M: the map load's spawn has no owner
    //     test]; the relation table (TACTICAL_COMBAT §2.10 [H]: an Is_Neutral player is 2 towards everyone; every combat
    //     path reads 1) keeps them out of combat [port: the table is read when the battle is built, so a Make_Enemy made
    //     before the battle counts, one made during it does not];
    //   * map1 t03 (company expansion 0x2ab060, after the record loop [H]): a company / squadron type (Company_Units /
    //     Squadron_Units) is not an object of its own: each one, in map order, becomes its members through the company
    //     spawn 0x29e960 (every member created at the placement's position and facing for its owner, then the TEAM helper of
    //     REMAINING_GAPS §3.4) and the company object is removed; with a hint (0x482) every member gets HINT and the hint;
    //   * everything else (props, markers): inert store objects.
    // MARKER objects with an owner are remembered for §3.2 (bt_markers_); the start markers are also recognised by name
    // when the type is missing from the data [port: synthetic maps].
    const objects::GameObjectTypes& types = catalog_->types();
    const TypeCrcIndex& index = catalog_->type_crc_index();
    static const objects::BehaviorTypeId kMarker = objects::behavior_type_id("MARKER");
    static const objects::BehaviorTypeId kUnitAi = objects::behavior_type_id("UNIT_AI");
    const auto& names = types.raw().types().name_crc;
    // a placement's LAND_OBSTACLE stamp / SPACE_OBSTACLE static entry (id mv::map_stamp_id) moves to the
    // object spawned for it, so combat's per-object cell query (PassabilityGrid::occupies, the slot-43 aim walk) finds it and
    // the entry leaves with the object (land_obstacles_sync / space_obstacles_sync). A Map_Load_Spawn_Table pick drops the
    // placeholder's footprint and gets the spawned type's (MOVEMENT §1.3 / §2.2: the behaviours stamp on attach, the
    // placeholder is removed); a placement that spawns nothing (no pick, a skipped map company, a failed spawn) loses it.
    auto own_obstacles = [&](const terrain::ObjectPlacement& p, objects::TypeIndex spawned, objects::ObjectHandle h) {
        if (!movement_) return;
        const mv::ObjectId from = mv::map_stamp_id(static_cast<size_t>(&p - map_.objects.data()));
        const bool live = mode.primary().alive(h);
        const bool same = live && spawned == index.find(p.type_crc);
        if (space_) {
            mv::SpaceOccupancy& occ = movement_->space();
            if (same && occ.rekey_static(from, mode.primary().id(h))) return;
            occ.remove_static(from);
            if (live) space_obstacle_attach(mode, h);
        } else {
            mv::PassabilityGrid& grid = movement_->grid();
            if (same && grid.rekey(from, mode.primary().id(h))) return;
            grid.unstamp(from);
            if (live && mode.primary().has_behavior(h, objects::beh::LandObstacle)) land_obstacle_attach(mode, h);
        }
    };
    // AI_GALACTIC_TOKENS §9.4: a pad's base level byte +0x39C (mini 0x0B) for the persistence add (non-zero ones only).
    auto note_pad = [&](const terrain::ObjectPlacement& p, objects::ObjectHandle h) {
        if (!mode.primary().alive(h) || pad_behavior() == objects::kNoBehavior || !mode.primary().has_behavior(h, pad_behavior())) return;
        const objects::ObjectId id = mode.primary().id(h);
        // #334 t03: the pad's pre-placed type (pad data 0x476/1 mini 2), for setup's pre-build (ascending pad)
        const uint32_t pc = placement_preplaced_crc(p);
        if (const objects::TypeIndex u = pc != 0 ? index.find(pc) : objects::kNone; u != objects::kNone && u < types.size()) {
            const auto it = std::lower_bound(map_preplaced_.begin(), map_preplaced_.end(), id,
                                             [](const PreplacedPad& e, objects::ObjectId v) { return e.pad < v; });
            if (it == map_preplaced_.end() || it->pad != id) map_preplaced_.insert(it, PreplacedPad{id, u});
        }
        const int32_t level = placement_base_level(p);
        if (level == 0) return;
        const auto it = std::lower_bound(pad_levels_.begin(), pad_levels_.end(), id,
                                         [](const std::pair<objects::ObjectId, int32_t>& e, objects::ObjectId v) { return e.first < v; });
        if (it == pad_levels_.end() || it->first != id) pad_levels_.insert(it, {id, level});
    };
    // q6 t28 (TERRAIN_WATER_POST 1.6): the placement's 0x482 hint name goes on the object created for it (the GOM loader
    // loads it into the object's hint holder). [port] A Map_Load_Spawn_Table pick does not inherit it (the placeholder that
    // held it is removed; whether the original copies it over is not read).
    auto note_hint = [&](const terrain::ObjectPlacement& p, objects::ObjectHandle h) {
        bt_note_record(mode, p, h);  // 0x4B7 behaviours, 0x46E marker name
        if (p.hint.empty() || !mode.primary().exists(h)) return;
        // q6 t32 (Q6_T30 §3 [H]): the reader skips chunk 0x482 when the object has no hint pack, that is no HINT from its
        // type or the record's 0x4B7 list: such an object gets no hint (FoC _SPACE_PLANET_AETENII_PIRACY has two).
        static const objects::BehaviorTypeId kHintBeh = objects::behavior_type_id("HINT");
        if (!mode.primary().has_behavior(h, kHintBeh)) {
            ++map_stats_.hints_skipped;
            return;
        }
        const objects::ObjectId id = mode.primary().id(h);
        const auto it = std::lower_bound(map_hints_.begin(), map_hints_.end(), id,
                                         [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
        if (it == map_hints_.end() || it->first != id) map_hints_.insert(it, {id, p.hint});
    };
    const bool skirmish = skirmish_land() || skirmish_map();
    // skai t22 (SKAI_T22_SPACE_AI_RE Q1.1, Part 3 [H]): in a space skirmish the team-marker swap (0x295cf0) creates the
    // start station before the skirmish start (0xeed80) deletes and rebuilds the threat grid, so it never joins the new
    // grid's owner lists (its cells and threat come back at the first re-projection): the same store flag as skai t15's
    // pre-built land structures (objects::kFlagNoAiOwnerList, set there in bt_skirmish_base).
    auto note_stale = [&](const terrain::ObjectPlacement& p, objects::ObjectHandle h) {
        const size_t pi = static_cast<size_t>(&p - map_.objects.data());
        if (!space_ || !skirmish_map() || pi >= bt_team_swap_.size() || bt_team_swap_[pi] == 0 || !mode.primary().alive(h))
            return;
        mode.primary().set_flag(h, objects::kFlagNoAiOwnerList);
    };
    // storyb t16 (STORY_T04 §7.1 [H]): an Is_Decoration map object goes to retail's secondary store (objects::kFlagMapDecoration).
    auto note_decoration = [&](objects::TypeIndex t, objects::ObjectHandle h) {
        if (mode.primary().alive(h) && t < types.size() && types.get(t, objects::tags::Is_Decoration)) {
            mode.primary().set_flag(h, objects::kFlagMapDecoration);
            ++map_stats_.decorations;
        }
    };
    // #335 (MapPlacementPose): the placement's tilt (non-movers) and mini 0x2B, kept by object id with the spawn health.
    auto note_pose = [&](const terrain::ObjectPlacement& p, objects::TypeIndex t, objects::ObjectHandle h) {
        if (!mode.primary().alive(h)) return;
        MapPose r;
        r.id = mode.primary().id(h);
        uint32_t alt = 0;
        if (terrain::raw_u32(p.placement_raw, 0x2B, alt)) r.alt = static_cast<int32_t>(alt);
        float rot[3] = {p.rotation_deg[0], p.rotation_deg[1], p.rotation_deg[2]};
        (void)terrain::raw_f32x3(p.placement_raw, 0x12, rot);  // 0x39ce40: mini 0x12 overwrites +0x90 after mini 05
        const bool mover = t < types.size() && types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Locomotor);
        constexpr float kDegToRad = 0.017453292f;
        if (!mover && std::isfinite(rot[0]) && std::isfinite(rot[1])) {
            r.tilt_x = rot[0] * kDegToRad;
            r.tilt_y = rot[1] * kDegToRad;
        }
        if (r.alt < 0 && r.tilt_x == 0.0f && r.tilt_y == 0.0f) return;
        r.spawn_health = mode.primary().health(h);
        const auto it = std::lower_bound(map_poses_.begin(), map_poses_.end(), r.id,
                                         [](const MapPose& e, objects::ObjectId v) { return e.id < v; });
        if (it == map_poses_.end() || it->id != r.id) map_poses_.insert(it, r);
    };
    struct CompanyPlacement {
        const terrain::ObjectPlacement* pl;
        objects::TypeIndex type;
        int32_t owner;
        bool record;  // false: a Map_Load_Spawn_Table pick (the placeholder's record data is not carried over)
    };
    std::vector<CompanyPlacement> companies;  // expanded after the record loop, map order
    // #498 / #414: during map load (!team_swaps), objects run retail's object-parse order (0x3a4820 model start frame,
    // vf7 Attach for UNIT_AI 0x550ed0 and IDLE 0x62dd40) followed by map-load finish vf10 (0x3a0930: serviced behaviours
    // in reverse attach order, then non-serviced overrides including TERRAIN_TEXTURE_MODIFICATION's stamp draws on land).
    // Skirmish team-marker pads (team_swaps == true) run outside the map-init window through vf9, with no TTM stamps.
    objects::ObjectStore& map_store = mode.primary();
    if (!team_swaps) {
        map_store.on_model_create = [this, &mode, &rng](objects::ObjectStore& st, objects::ObjectHandle h) {
#ifdef ALAMO_SIM_HAVE_ANIM
            const objects::TypeIndex mt = st.type(h);
            if (mt == objects::kNone || mt >= catalog_->types().size()) return;
            if (anim_) {
                anim_->create_on_load(mode, st.id(h), mt, rng, oi_global_frame_);
            } else if (SimAnimation* src = bt_map_models()) {
                src->draw_start_frame_on_load(mode, mt, rng);
            }
#else
            (void)st, (void)h;
#endif
        };
        map_store.on_behavior_attach = [this, &mode, &rng](objects::ObjectStore& st, objects::ObjectHandle h, objects::BehaviorTypeId id) {
            if (id == kUnitAi && kUnitAi != objects::kNoBehavior) {
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
                const ai::tactical::UnitAiStamps s = ai::tactical::draw_unit_ai_stamps(rng, frame_);
                const int32_t reproj = s.reprojection_check, second = s.second;
#else
                const auto f = static_cast<int32_t>(frame_);
                const int32_t reproj = f + rng.range_int(0, 300) - 300;
                const int32_t second = f + rng.range_int(0, 150) - 150;
#endif
                const objects::ObjectId oid = st.id(h);
                const auto it = std::lower_bound(map_unit_ai_stamps_.begin(), map_unit_ai_stamps_.end(), oid,
                                                 [](const MapUnitAiStamps& e, objects::ObjectId v) { return e.id < v; });
                if (it == map_unit_ai_stamps_.end() || it->id != oid) map_unit_ai_stamps_.insert(it, {oid, reproj, second});
            } else if (id == objects::beh::Idle) {
#ifdef ALAMO_SIM_HAVE_ANIM
                if (anim_) anim_->attach_idle_on_load(mode, st.id(h), rng, oi_global_frame_);
                else (void)SimAnimation::draw_idle_timer(rng, oi_global_frame_);
#else
                (void)mode, (void)st, (void)h;
                (void)rng.range_int(210, 450);
#endif
            }
        };
        if (!space_) {
            map_store.on_map_init = [this, &rng](objects::ObjectStore& st, objects::ObjectHandle h, objects::BehaviorTypeId id) {
                bt_ttm_stamp(st, h, id, rng);
            };
        }
        map_store.set_map_init(true);
    }
    for (const terrain::ObjectPlacement& pl : map_.objects) {
        // bkg3 b0028 / map1 t05 (BKG3_RE_ANSWERS Q3.2 [H]): the object reader 0x39ce40 sets +0x3CB from mini 0x29 for every
        // map placement (campaign, story and skirmish maps alike), so a placement with byte 0 spawns nothing from its hangar
        // lists; a skirmish's team-marker structures get 0 from the swap. Absent mini: the creation value (on).
        const size_t pi_map = static_cast<size_t>(&pl - map_.objects.data());
        const bool is_swap = skirmish && pi_map < bt_team_swap_.size() && bt_team_swap_[pi_map] != 0;
        if (is_swap != team_swaps) continue;
        const bool byte_off = placement_garrison_spawn(pl) == 0;
        hg_spawn_off_ = byte_off || is_swap;
        objects::TypeIndex t = index.find(pl.type_crc);
        static const objects::BehaviorTypeId kSpawnSquadron = objects::behavior_type_id("SPAWN_SQUADRON");
        if (byte_off && t != objects::kNone && t < types.size() && kSpawnSquadron != objects::kNoBehavior &&
            types.has_behavior(t, objects::BehaviorSet::Union, kSpawnSquadron))
            ++map_stats_.hangar_off;
        int32_t owner = static_cast<int32_t>(pl.owner);
        const Vec3 pos{pl.position[0], pl.position[1], pl.position[2]};
        const Vec3 face = yaw_facing(pl.rotation_deg[2]);
        if (t == objects::kNone || t >= types.size()) {
            const uint8_t k = marker_kind(pl.type_crc);
            if (k == kMkDeathStar && !bt_have_ds_) {
                bt_ds_pos_ = {pos.x, pos.y, space_ ? 0.0f : pos.z};
                bt_have_ds_ = true;
            } else if (k != kMkOther) {
                MapMarker m;
                m.kind = k;
                m.owner = owner;
                m.pos = pos;
                m.facing = face;
                m.map_id = static_cast<int32_t>(pl.object_id);
                bt_markers_.push_back(m);
            } else {
                ++map_stats_.unknown_types;
            }
            continue;
        }
        bool picked = false;  // a Map_Load_Spawn_Table pick (no hint)
        if (const auto table = spawn_table(types, t); !table.empty()) {
            ++map_stats_.spawn_tables;
            const float w = table.back().second;
            const float r1 = rng.range_float(0.0f, 1.0f);
            if (!(r1 >= 1.0f - w)) {  // no spawn: the placeholder goes
                own_obstacles(pl, objects::kNone, objects::ObjectHandle{});
                continue;
            }
            const float r2 = rng.range_float(0.0f, w);
            objects::TypeIndex pick = table.back().first;
            for (const auto& [x, cum] : table)
                if (cum >= r2) {
                    pick = x;
                    break;
                }
            t = pick;
            picked = true;
            bt_secondary_type_ = t;  // #1239: retail keeps the last deferred pick (DAT_140b30570, 0x2b0a20 [H])
            hg_spawn_off_ = false;  // map1 (Q6_T30 1): the pick is a new object from the generic create, +0x3CB its creation value
            ++map_stats_.spawn_table_picks;
            bt_used_ = true;
            int32_t aff = -1;
            const std::span<const std::string_view> af = types.get(t, objects::tags::Affiliation);
            for (size_t p = 0; p < galaxy_->players().size() && aff < 0; ++p) {
                const uint32_t f = galaxy_->players()[p].faction;
                if (f >= galaxy_->rules().factions.size()) continue;
                for (const std::string_view a : af)
                    if (iequal_trim(a, galaxy_->rules().factions[f].name)) {
                        aff = static_cast<int32_t>(p);
                        break;
                    }
            }
            if (aff >= 0 && bt_owner_valid(aff)) owner = aff;
        }
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = face;
        // [port] #1605 tier 1: TR's space-demo hint markers use both the model nose
        // (-Y, Orinda) and the editor arrow (+X, Hapan Assault). Teleport_And_Face
        // copies the marker's axis. Pick the one facing into the engagement, without
        // rotating placed models or changing an already inward-facing formation.
        if (space_demo() && !pl.hint.empty() && kMarker != objects::kNoBehavior &&
            types.has_behavior(t, objects::BehaviorSet::Union, kMarker)) {
            const Vec3 arrow{-face.y, face.x, 0.0f};
            const float inward = -(face.x * pos.x + face.y * pos.y);
            const float lateral = -(arrow.x * pos.x + arrow.y * pos.y);
            // Require a clear broadside. A diagonal approach (Orinda's flank) keeps its authored yaw.
            if (lateral > 2.0f * std::fabs(inward)) sp.facing = arrow;
        }
        const uint8_t kind = marker_kind(names[t]);
        if (kind == kMkDeathStar && !bt_have_ds_) {  // battle host: super-weapon spawner 0x2a00b0 (TACTICAL_GAPS §4.8)
            bt_ds_pos_ = {pos.x, pos.y, space_ ? 0.0f : pos.z};
            bt_have_ds_ = true;
        }
        if (static_cast<uint32_t>(t) < rules_->types.size() && !rules_->type(static_cast<uint32_t>(t)).members.empty()) {
            own_obstacles(pl, objects::kNone, objects::ObjectHandle{});  // the company object goes; its members stamp
            companies.push_back({&pl, t, owner, !picked});
            continue;
        }
        const bool mobile = types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Locomotor);
        const bool selectable = types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Selectable);
        objects::ObjectHandle placed{};
        if (!mobile && s4_placement(mode, t, sp, pl.health_fraction, &placed)) {  // S4: capture points / garrison structures
            own_obstacles(pl, t, placed);
            note_pad(pl, placed);
            if (!picked) note_hint(pl, placed);
            note_stale(pl, placed);
            note_decoration(t, placed);
            // a SELECTABLE one (Secondary_Abandoned_Sensor: Tactical_Health 700, Structure, Neutral at start) is a
            // combat object too, so Destroy_Structure / attack orders can kill it; whatever its map owner (the Is_Neutral
            // player's objects are skipped by the target scan, TACTICAL_COMBAT §2.2). [port] a third party: never decides
            // victory nor counts in a side's power (the shipped ones are Victory_Relevant No).
            if (selectable && placed && rules_->type(static_cast<uint32_t>(t)).members.empty()) {
                const uint32_t pi = bt_adopt_built(mode, placed, owner, pl.health_fraction, &rng, true);
                if (pi < parts_.size()) parts_[pi].third = true;
            }
            note_pose(pl, t, placed);
            continue;
        }
        if (mobile || selectable) {
            const objects::ObjectHandle h = mode.spawn(sp, pl.health_fraction);
            own_obstacles(pl, t, h);
            note_pad(pl, h);
            if (!picked) note_hint(pl, h);
            note_stale(pl, h);
            note_decoration(t, h);
            bt_adopt_built(mode, h, owner, pl.health_fraction, &rng, true);  // #334 t01: any owner
            note_pose(pl, t, h);
            continue;
        }
        const objects::ObjectHandle h = mode.spawn(sp, pl.health_fraction);
        own_obstacles(pl, t, h);
        note_pad(pl, h);
        if (!picked) note_hint(pl, h);
        note_stale(pl, h);
        note_decoration(t, h);
        note_pose(pl, t, h);
        if (kMarker != objects::kNoBehavior && types.has_behavior(t, objects::BehaviorSet::Union, kMarker) && owner >= 0) {
            MapMarker m;
            m.id = mode.primary().exists(h) ? mode.primary().id(h) : objects::kNoObjectId;
            m.type = t;
            m.kind = kind;
            m.owner = owner;
            m.pos = pos;
            m.facing = sp.facing;
            m.map_id = static_cast<int32_t>(pl.object_id);
            for (const std::string_view s : types.get(t, objects::tags::Marker_For_Specific_Object_Type)) {
                const objects::TypeIndex x = types.resolve_name(ascii_trim(s));
                if (x != objects::kNone && x < types.size()) m.specific.push_back(x);
            }
            bt_markers_.push_back(std::move(m));
        } else if (kind != kMkOther && kind != kMkDeathStar) {  // a start marker type without MARKER behaviour [port]
            MapMarker m;
            m.type = t;
            m.kind = kind;
            m.owner = owner;
            m.pos = pos;
            m.facing = face;
            m.map_id = static_cast<int32_t>(pl.object_id);
            bt_markers_.push_back(std::move(m));
        }
    }
    hg_spawn_off_ = false;
    map_store.set_map_init(false);
    map_store.on_map_init = nullptr;
    map_store.on_model_create = nullptr;
    map_store.on_behavior_attach = nullptr;
    // company expansion (0x2ab060), after every record, in map order.
    for (const CompanyPlacement& c : companies) bt_expand_company(mode, *c.pl, c.type, c.owner, c.record);
}

// ---- map1: map record data, company expansion, starbase pick, escorts ---------------------------------------------------

std::string_view TacticalBattle::map_marker_name(objects::ObjectId id) const {
    const auto it = std::lower_bound(map_marker_names_.begin(), map_marker_names_.end(), id,
                                     [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
    return it != map_marker_names_.end() && it->first == id ? std::string_view(it->second) : std::string_view();
}

bool TacticalBattle::start_camera_focus(int32_t player, Vec3& out) const {
    if (!have_focus_ || player < 0 || player != focus_player_) return false;
    out = focus_;
    return true;
}

Vec3 TacticalBattle::start_look_at(const TacticalMode& mode, int32_t player) const {
    Vec3 f{};
    if (start_camera_focus(player, f)) return {f.x, f.y, 0.0f};
    const objects::ObjectStore& st = mode.primary();
    double sx = 0, sy = 0;
    uint32_t n = 0;
    if (movement_)
        for (const objects::ObjectId id : movement_->unit_ids()) {
            const objects::ObjectHandle h = st.find(id);
            if (!st.alive(h) || st.owner(h) != player) continue;
            sx += st.position(h).x;
            sy += st.position(h).y;
            ++n;
        }
    if (n) return {static_cast<float>(sx / n), static_cast<float>(sy / n), 0.0f};
    const tactical::Aabb& bb = mode.bounds();
    return {0.5f * (bb.min.x + bb.max.x), 0.5f * (bb.min.y + bb.max.y), 0.0f};
}

void TacticalBattle::bt_note_record(TacticalMode& mode, const terrain::ObjectPlacement& pl, objects::ObjectHandle h) {
    // map1 t04 (Q6_T30 3 [H]): the base record reader 0x39c3a0 -> 0x39cca0 reads chunk 0x4B7 and attaches each listed
    // behaviour to the object (every shipped entry is HINT: how types without HINT in XML carry one); chunk 0x46E goes into
    // the object's marker data pack when it has one (MARKER, #70 t08 below). A behaviour the object already has is not
    // attached twice [port: ObjectStore::add_behavior].
    objects::ObjectStore& st = mode.primary();
    if (!st.exists(h)) return;
    for (const terrain::ObjectPlacement::ExtraBehavior& e : pl.extra_behaviors) {
        const objects::BehaviorTypeId b = objects::behavior_type_id_from_crc(e.name_crc);
        if (b != objects::kNoBehavior && st.add_behavior(h, b)) ++map_stats_.extra_behaviors;
    }
    if (pl.marker_name.empty()) return;
    // #70 t08 (legacy docs/re/Q6_T30_FIND_HINT_ORDER.md §3 [H]): the marker data pack (obj +0x1b8) exists only when MARKER is
    // attached, and the reader skips chunk 0x46E without it: an object without MARKER (type or 0x4B7) keeps no name.
    if (!st.has_behavior(h, objects::beh::Marker)) {
        ++map_stats_.marker_names_skipped;
        return;
    }
    ++map_stats_.marker_names;
    const objects::ObjectId id = st.id(h);
    const auto it = std::lower_bound(map_marker_names_.begin(), map_marker_names_.end(), id,
                                     [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
    if (it == map_marker_names_.end() || it->first != id) map_marker_names_.insert(it, {id, pl.marker_name});
}

void TacticalBattle::bt_company_types(uint32_t company, std::vector<uint32_t>& out) const {
    // The types a spawned company needs in the battle tables (as script_spawn_company): its members, itself and its TEAM
    // object / behaviour types; a plain type: itself.
    auto add = [&out](uint32_t t) {
        if (std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
    };
    if (company >= catalog_->types().size()) return;
    if (company >= rules_->types.size() || rules_->type(company).members.empty()) {
        add(company);
        return;
    }
    Participant P;
    P.type = company;
    const std::vector<uint32_t> members = spawn_types(P);
    for (const uint32_t m : members) add(m);
    add(company);
    uint32_t ot = 0xFFFFFFFFu, bt = 0xFFFFFFFFu, squad = 0;
    if (!members.empty() && bt_team(company, members.front(), ot, bt, squad)) {
        add(ot);
        add(bt);
    }
}

void TacticalBattle::bt_sky_domes(TacticalMode& mode) {
    // storyb t16 (legacy docs/re/STORYB_T16_SKY_DOME.md [H]; land 0x3bc1c0, space 0x4d98c0, from the post-load start): one object
    // per non-empty sky dome name (TEE minis 0x19 / 0x1A) of the picked environment that names a type, made with the plain
    // create in the PRIMARY store (Is_Decoration only matters to the map object reader), owner = the first Is_Neutral
    // faction's player, facing (roll A, pitch 0, yaw B) from the dome's two angles. Land position: half the terrain box
    // per axis (x = width x spacing / 2, y = height x spacing / 2, z = (max(0, top) - min(0, bottom)) / 2); space: the
    // origin. [port] the roll is not kept (the store facing is a direction); not saved separately (a store object).
    if (env_index_ >= map_.environments.environments.size()) return;
    const terrain::Environment& env = map_.environments.environments[env_index_];
    const objects::GameObjectTypes& types = catalog_->types();
    const int32_t owner = galaxy_->neutral_player();
    Vec3 pos{0.0f, 0.0f, 0.0f};
    if (!space_ && map_.terrain.present) {
        float lo = 0.0f, hi = 0.0f;
        for (const int16_t h : map_.terrain.heights) {
            const float z = static_cast<float>(h) * terrain::kHeightScale;
            lo = std::min(lo, z);
            hi = std::max(hi, z);
        }
        pos = Vec3{std::fabs(static_cast<float>(map_.terrain.width) * terrain::kVertexSpacing) / 2.0f,
                   std::fabs(static_cast<float>(map_.terrain.height) * terrain::kVertexSpacing) / 2.0f, std::fabs(hi - lo) / 2.0f};
    }
    for (int k = 0; k < 2; ++k) {
        const std::string_view name = ascii_trim(env.skydome[k]);
        if (name.empty()) continue;
        const objects::TypeIndex t = types.resolve_name(name);
        if (t == objects::kNone || t >= types.size()) continue;
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = yaw_facing(env.skydome_angle_deg[k][1]);
        (void)mode.primary().create(sp);
        ++map_stats_.sky_domes;
    }
}

void TacticalBattle::bt_expand_company(TacticalMode& mode, const terrain::ObjectPlacement& pl, objects::TypeIndex t, int32_t owner,
                                       bool record) {
    // map1 t03 (company expansion 0x2ab060 [H]): the company spawn 0x29e960 creates every member (Company_Units / Squadron_Units
    // order) at the company's position and facing for its owner, runs the TEAM helper (REMAINING_GAPS §3.4), and the company
    // object is removed. Members of a company with HINT and a hint get HINT (when they lack it) and a copy of the hint; the
    // company object is not findable. [M] 0x29e960 adopts nothing (as Lua Spawn_Unit's company path, deploy_script_): the
    // load's post-load pass gives each member its coordinator. #334 t01: a company of an Is_Neutral owner is a battle company
    // like any other (inert store objects only without a combat system); [M] obj +0x3C8 (mini 0x28) copied to the members
    // is not modelled.
    const auto ct = static_cast<uint32_t>(t);
    if (ct >= catalog_->types().size() || ct >= rules_->types.size() || rules_->type(ct).members.empty()) return;
    ++map_stats_.companies;
    objects::ObjectStore& st = mode.primary();
    const Vec3 pos{pl.position[0], pl.position[1], pl.position[2]};
    const Vec3 face = yaw_facing(pl.rotation_deg[2]);
    static const objects::BehaviorTypeId kHint = objects::behavior_type_id("HINT");
    // q6 t31 (Q6_T30 §1 / §3 [H]): only a company object with HINT (its type, or the record's 0x4B7 list) has a hint pack
    // for chunk 0x482, so only then do its members inherit.
    bool company_hint = kHint != objects::kNoBehavior &&
                        catalog_->types().has_behavior(t, objects::BehaviorSet::Union, kHint);
    for (const terrain::ObjectPlacement::ExtraBehavior& e : pl.extra_behaviors)
        company_hint = company_hint || (kHint != objects::kNoBehavior && objects::behavior_type_id_from_crc(e.name_crc) == kHint);
    const bool hinted = record && !pl.hint.empty() && company_hint;
    if (record && !pl.hint.empty() && !company_hint) ++map_stats_.hints_skipped;
    // storyb t17 (Q6_T30 §1 [H]: "every object created for it"): the TEAM containers the company spawn makes get the hint too
    // (UM01 Find_Hint("URBAN_HUMAN_CIV_TEAM", "first1")).
    auto give_hint = [&](objects::ObjectHandle h) {
        if (!hinted || !st.exists(h)) return;
        if (kHint != objects::kNoBehavior) (void)st.add_behavior(h, kHint);
        const objects::ObjectId id = st.id(h);
        const auto it = std::lower_bound(map_hints_.begin(), map_hints_.end(), id,
                                         [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
        if (it == map_hints_.end() || it->first != id) map_hints_.insert(it, {id, pl.hint});
    };
    auto inherit = [&](objects::ObjectHandle h) {
        ++map_stats_.company_members;
        give_hint(h);
    };
    Participant P;
    P.galactic_id = objects::kNoObjectId;
    P.owner = owner;
    P.type = ct;
    if (!combat_ || !bt_rng_) {  // #334 t01: an Is_Neutral owner's company is a battle company too
        std::vector<objects::ObjectHandle> made;
        for (const uint32_t m : spawn_types(P)) {
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(m);
            sp.owner = owner;
            sp.position = pos;
            sp.facing = face;
            made.push_back(mode.spawn(sp, 1.0f));
            inherit(made.back());
        }
        // storyb t16 (STORY_T04 §7.1: retail UM01 has 14 URBAN_HUMAN_CIV_TEAM + 2 WOOKIE_TEAM for its Neutral prisoner
        // companies; battle companies since #334 t01): the company spawn runs the TEAM helper (REMAINING_GAPS §3.4) for an
        // inert company (no combat system) too - one store object of the team type per Max_Squad_Size chunk, at the chunk's
        // centroid, owner / facing of its first member, after every member. [port] The containers are inert like the
        // members (no Container record, no movement unit).
        uint32_t team_obj = 0xFFFFFFFFu, team_beh = 0xFFFFFFFFu, squad = 0;
        if (!made.empty() && st.exists(made.front()) &&
            bt_team(ct, static_cast<uint32_t>(st.type(made.front())), team_obj, team_beh, squad) && squad > 0) {
            for (size_t s0 = 0; s0 < made.size(); s0 += squad) {
                const size_t end = std::min(made.size(), s0 + squad);
                Vec3 c{0.0f, 0.0f, 0.0f};
                for (size_t i = s0; i < end; ++i) {
                    const Vec3 p = st.position(made[i]);
                    c.x = c.x + p.x;
                    c.y = c.y + p.y;
                    c.z = c.z + p.z;
                }
                const float inv = static_cast<float>(end - s0);
                objects::SpawnParams sp;
                sp.type = static_cast<objects::TypeIndex>(team_obj);
                sp.owner = st.owner(made[s0]);
                sp.position = Vec3{c.x / inv, c.y / inv, c.z / inv};
                sp.facing = st.facing(made[s0]);
                give_hint(st.create(sp));
                ++map_stats_.neutral_teams;
            }
        }
        return;
    }
    P.side = owner_side(owner);
    P.built = true;
    P.map = true;
    P.third = owner != req_.info.defender && owner != req_.info.attacker && owner_side(owner) < 2;  // slots 2.. count
    P.pop = 0.0f;
    const auto& gt = galaxy_->rules().types;
    P.power = ct < gt.size() ? gt[ct].ai_combat_power : 0.0f;
    const size_t n = spawn_types(P).size();
    for (size_t k = 0; k < n; ++k) P.spots.emplace_back(pos, face);
    const auto pi = static_cast<uint32_t>(parts_.size());
    parts_.push_back(std::move(P));
    const size_t u0 = units_.size(), c0 = containers_.size();
    deploy_script_ = true;
    deploy(mode, pi, *bt_rng_);
    deploy_script_ = false;
    for (size_t k = u0; k < units_.size(); ++k) inherit(units_[k].h);
    for (size_t k = c0; k < containers_.size(); ++k) give_hint(containers_[k].h);  // its TEAM containers
    bt_used_ = true;
}

void TacticalBattle::bt_pick_starbase() {
    // map1 t07 (REMAINING_GAPS §3.2 step 1, 0x407b60 [H]): the space starbase is the first DUMMY_STAR_BASE type (type order
    // [M: the list's order]) whose Base_Level equals the battle's starbase level (D +0x148) and that is affiliated with the
    // record defender's faction (0x3751a0); it is spawned for the defender. Any behaviour list counts (retail STARBASES.XML
    // names DUMMY_STAR_BASE under <Behavior>, not <SpaceBehavior>). No such type: the galactic starbase's own type
    // [port].
    if (!space_) return;
    static const objects::BehaviorTypeId kStarBase = objects::behavior_type_id("DUMMY_STAR_BASE");
    const int32_t def = req_.info.defender;
    if (kStarBase == objects::kNoBehavior || def < 0 || static_cast<size_t>(def) >= galaxy_->players().size()) return;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(def)].faction;
    if (f >= galaxy_->rules().factions.size()) return;
    const std::string& faction = galaxy_->rules().factions[f].name;
    const objects::GameObjectTypes& types = catalog_->types();
    for (Participant& p : parts_) {
        if (!p.starbase || p.reserve) continue;
        for (uint32_t t = 0; t < types.size(); ++t) {
            const auto ti = static_cast<objects::TypeIndex>(t);
            if (!types.has_behavior(ti, objects::BehaviorSet::Union, kStarBase) || types.get(ti, objects::tags::Base_Level) != req_.base_level) continue;
            bool aff = false;
            for (const std::string_view a : types.get(ti, objects::tags::Affiliation)) aff = aff || iequal_trim(a, faction);
            if (!aff) continue;
            if (p.type != t) {
                p.type = t;
                const auto& gt = galaxy_->rules().types;
                p.power = t < gt.size() ? gt[t].ai_combat_power : 0.0f;  // side power from the spawned type
                if (std::find(types_used_.begin(), types_used_.end(), t) == types_used_.end()) types_used_.push_back(t);
            }
            map_stats_.starbase_picked = true;
            break;
        }
        break;
    }
}

void TacticalBattle::bt_space_escorts(uint8_t side) {
    // map1 t07 (REMAINING_GAPS §3.2 steps 6 / 7 [H]): in space, every start unit's Space_Escort_Unit_Types (list order, a
    // name listed twice spawns twice) is spawned for the unit's owner and appended to the side's start list (flag +0x3a6 = 1),
    // so the formation placement places the escorts after the listed units. [port] One built participant per escort entry.
    if (!space_) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const size_t n0 = parts_.size();
    for (size_t i = 0; i < n0; ++i) {
        const Participant& u = parts_[i];
        if (u.reserve || u.starbase || u.structure || u.built || u.side != side || u.type >= types.size()) continue;
        const std::vector<objects::TypeIndex> esc = types.get_type_refs(static_cast<objects::TypeIndex>(u.type), objects::tags::Space_Escort_Unit_Types);
        for (const objects::TypeIndex x : esc) {
            if (x == objects::kNone || x >= types.size() || static_cast<uint32_t>(x) >= rules_->types.size()) continue;
            Participant e;
            e.galactic_id = objects::kNoObjectId;
            e.owner = parts_[i].owner;
            e.type = static_cast<uint32_t>(x);
            e.side = side;
            e.built = true;
            e.escort = true;
            const auto& gt = galaxy_->rules().types;
            e.power = e.type < gt.size() ? gt[e.type].ai_combat_power : 0.0f;
            parts_.push_back(std::move(e));
            ++map_stats_.escorts;
            bt_used_ = true;
        }
    }
}

// ---- post-load placement of the galactic forces (REMAINING_GAPS §3.2, 0x2a1eb0) -------------------------------------

void TacticalBattle::bt_place_forces(TacticalMode& mode, SimRng& rng, const ParallelFor& pf) {
    const objects::GameObjectTypes& types = catalog_->types();
    const int32_t def = req_.info.defender, att = req_.info.attacker;
    auto flat = [this](Vec3 p) { return space_ ? Vec3{p.x, p.y, 0.0f} : p; };
    auto of_kind = [this](uint8_t k) {
        std::vector<size_t> out;
        for (size_t i = 0; i < bt_markers_.size(); ++i)
            if (bt_markers_[i].kind == k) out.push_back(i);
        return out;
    };
    auto take = [&](size_t i, Participant& p) {
        bt_markers_[i].used = true;
        p.spots.emplace_back(flat(bt_markers_[i].pos), bt_markers_[i].facing);
    };
    // 1. Starbase (space): one of the Space Station markers, synced int(0, n - 1) when n >= 2. The participant's
    //    type is the defender faction's DUMMY_STAR_BASE of the battle's starbase level (bt_pick_starbase, 0x407b60), spawned
    //    for the record defender; the local camera focus is that marker when the defender is local (start_camera_focus). The
    //    space-station super-weapon registration (0x35c520, Is_Special_Weapon_In_Space) is the deploy's l1_register [port:
    //    no shipped starbase has the flag].
    have_focus_ = false;
    for (Participant& p : parts_) {
        if (!p.starbase || p.reserve) continue;
        const std::vector<size_t> st = of_kind(kMkStation);
        if (!st.empty()) {
            const size_t k = st.size() >= 2 ? static_cast<size_t>(rng.range_int(0, static_cast<int32_t>(st.size()) - 1)) : 0u;
            take(st[k], p);
            if (def >= 0) {  // spawned for the record defender, on the defender's side
                p.owner = def;
                p.side = 0;
            }
            have_focus_ = true;
            focus_ = flat(bt_markers_[st[k]].pos);
            focus_player_ = def;
            bt_used_ = true;
        }
        break;
    }
    // Structure markers present at all? [port] maps without any keep the formation fallback for the structures.
    bool structure_markers = false;
    for (const MapMarker& m : bt_markers_)
        structure_markers = structure_markers || m.kind == kMkOrbital || m.kind == kMkInBase || m.kind == kMkOutBase || !m.specific.empty();
    // 2. Tactical_Additional_Structure_Type (+0x8d0): a temporary structure of that type for the defender when the planet has
    //    none yet (placed by step 4; the galactic temporary is killed after the placement: no galactic counterpart).
    const size_t n0 = parts_.size();
    for (size_t i = 0; i < n0; ++i) {
        if (!parts_[i].structure || parts_[i].built) continue;
        const objects::TypeIndex x = types.resolve_name(ascii_trim(types.get(parts_[i].type, objects::tags::Tactical_Additional_Structure_Type)));
        if (x == objects::kNone || x >= types.size()) continue;
        bool have = false;
        for (const Participant& q : parts_) have = have || (q.structure && q.type == static_cast<uint32_t>(x));
        if (have) continue;
        Participant p;
        p.owner = def;
        p.type = static_cast<uint32_t>(x);
        p.side = 0;
        p.structure = true;
        p.built = true;
        parts_.push_back(p);
        bt_used_ = true;
    }
    // 3. Place_Other_Type_At_Every_Specific_Marker_Position (+0x22f0): the other type at every unused specific marker that
    //    lists it, for the structure's owner (the spawned objects carry the structure's galactic id) [M: the land / space
    //    structure behaviour slot filter is not modelled].
    for (Participant& p : parts_) {
        if (!p.structure) continue;
        const objects::TypeIndex o = types.resolve_name(ascii_trim(types.get(p.type, objects::tags::Place_Other_Type_At_Every_Specific_Marker_Position)));
        if (o == objects::kNone || o >= types.size()) continue;
        p.other_type = static_cast<int32_t>(o);
        for (size_t i = 0; i < bt_markers_.size(); ++i) {
            const MapMarker& m = bt_markers_[i];
            if (!m.used && std::find(m.specific.begin(), m.specific.end(), o) != m.specific.end()) take(i, p);
        }
        p.unplaced = p.spots.empty();
        bt_used_ = true;
    }
    // 4. Other structures, two passes. Pass 1 places each structure that remembers a marker (+0x3b0, the
    //    galactic memory GalacticSim::structure_slot of its galactic object) on that marker when it is an In_Base or
    //    Out_Base marker, in-base first (#70 t07 [H]: 0x2a1eb0 searches those two lists only, and reads no used flag there:
    //    two structures that remember one marker share it). A memory that matches nothing (another marker kind, or no
    //    marker with that id) takes the structure's group pick still in pass 1, ahead of the structures without a memory
    //    (#70 follow-up, 0x2a1eb0 LAB_1402a3d19 [H]: the search falls through to the group cursor): a specific marker
    //    listing the type, else the Base_Position group (Orbital / In_Base / Out_Base; In_Base falls over to out-base and
    //    vice versa). [M] no group marker -> left to pass 0 (retail: such a structure goes to its unplaced list, placed
    //    after both passes on the next in-base, else out-base marker with +0x3ac 0xff and no memory written; and retail
    //    gates even a matched memory on the group being valid). Pass 0 places the rest: the same group pick, else any
    //    free in-base then out-base marker; none left -> not spawned. Spawned for the record defender. On placement the
    //    structure remembers the slot (+0x3ac: [M] the marker's index among the markers of its kind) and the marker
    //    (+0x3b0: [M] the marker's .ted object id, which the loader keeps
    //    as the object's id) in the galactic memory. [M] the space special-weapon rule.
    auto slot_of = [this](size_t mi) {
        int32_t n = 0;
        for (size_t i = 0; i < mi; ++i) n += bt_markers_[i].kind == bt_markers_[mi].kind ? 1 : 0;
        return n;
    };
    auto remember = [&](const Participant& p, size_t mi) {
        if (!slot_memory_ || !slot_memory_write_ || p.built || p.galactic_id == objects::kNoObjectId) return;
        slot_memory_->set_structure_slot(p.galactic_id, slot_of(mi), bt_markers_[mi].map_id);
    };
    auto first_free = [&](uint8_t k) -> int64_t {
        for (size_t i = 0; i < bt_markers_.size(); ++i)
            if (!bt_markers_[i].used && bt_markers_[i].kind == k) return static_cast<int64_t>(i);
        return -1;
    };
    // a specific marker listing the type, else the Base_Position group (with the in-base / out-base fall-over); -1 none
    auto group_pick = [&](const Participant& p) -> int64_t {
        for (size_t i = 0; i < bt_markers_.size(); ++i) {
            const MapMarker& m = bt_markers_[i];
            if (!m.used && std::find(m.specific.begin(), m.specific.end(), static_cast<objects::TypeIndex>(p.type)) != m.specific.end())
                return static_cast<int64_t>(i);
        }
        const std::string_view bp = ascii_trim(types.get(p.type, objects::tags::Base_Position));
        if (iequal_trim(bp, "Orbital")) return first_free(kMkOrbital);
        if (iequal_trim(bp, "In_Base")) return first_free(kMkInBase) >= 0 ? first_free(kMkInBase) : first_free(kMkOutBase);
        if (iequal_trim(bp, "Out_Base")) return first_free(kMkOutBase) >= 0 ? first_free(kMkOutBase) : first_free(kMkInBase);
        return -1;
    };
    std::vector<uint8_t> pass1(parts_.size(), 0);
    if (structure_markers && slot_memory_)
        for (size_t pi = 0; pi < parts_.size(); ++pi) {
            Participant& p = parts_[pi];
            if (!p.structure || p.starbase || p.other_type >= 0 || p.built || p.galactic_id == objects::kNoObjectId) continue;
            const galactic::GalacticSim::StructureSlot* mem = slot_memory_->structure_slot(p.galactic_id);
            if (!mem || mem->marker < 0) continue;
            // the in-base list first, then the out-base list (0x2a1eb0 order; it matters only when ids repeat); used or not
            int64_t hit = -1;
            for (const uint8_t k : {uint8_t{kMkInBase}, uint8_t{kMkOutBase}})
                for (size_t i = 0; i < bt_markers_.size() && hit < 0; ++i)
                    if (bt_markers_[i].kind == k && bt_markers_[i].map_id == mem->marker)
                        hit = static_cast<int64_t>(i);
            const bool matched = hit >= 0;
            if (!matched) hit = group_pick(p);  // #70 follow-up: the group cursor, still in pass 1
            if (hit < 0) continue;
            const size_t i = static_cast<size_t>(hit);
            take(i, p);
            p.owner = def >= 0 ? def : p.owner;
            remember(p, i);
            pass1[pi] = 1;
            if (matched) ++map_stats_.remembered_markers;
            bt_used_ = true;
        }
    if (structure_markers)
        for (size_t pi = 0; pi < parts_.size(); ++pi) {
            Participant& p = parts_[pi];
            if (!p.structure || p.starbase || p.other_type >= 0 || (pi < pass1.size() && pass1[pi] != 0)) continue;
            int64_t pick = group_pick(p);
            if (pick < 0) pick = first_free(kMkInBase) >= 0 ? first_free(kMkInBase) : first_free(kMkOutBase);
            if (pick < 0) {
                p.unplaced = true;
                continue;
            }
            take(static_cast<size_t>(pick), p);
            p.owner = def >= 0 ? def : p.owner;
            remember(p, static_cast<size_t>(pick));
            bt_used_ = true;
        }
    // Deploy: the starbase, then the structures (participant order), then the start forces.
    for (uint32_t i = 0; i < parts_.size(); ++i)
        if (parts_[i].starbase && !parts_[i].reserve) deploy(mode, i, rng);
    for (uint32_t i = 0; i < parts_.size(); ++i)
        if (parts_[i].structure && !parts_[i].reserve) {
            if (parts_[i].unplaced) parts_[i].deployed = true;  // not spawned: never deployed later either
            else deploy(mode, i, rng);
        }
    bt_ground_special_weapons(mode);  // step 4 pass 0's space special-weapon branch
    bt_standalone_space_weapons(mode);  // #725: the skirmish space map's faction weapons
    land_obstacles_sync(mode, pf);  // the starbase / structures stamp on attach, before the start forces are placed
    // 6 / 7. Facing slots and anchors: the first Defending Forces marker (position, facing); the attacker's entry marker =
    //    the farthest from the first non-attacker DUMMY_GROUND_STRUCTURE with a non-zero Reinforcement_Prevention_Radius
    //    [M: the 0x2a9ff0 filter], else the nearest to the first Defending Forces marker. Space: the attacker looks at the
    //    last Defending Forces marker. Formation placement 0x2a00b0: a land campaign defender walks the Defending Forces
    //    markers with the door layout (#709, bt_door_layout); [port] other sides = rows of 6 behind the anchor along the facing;
    //    Space_Escort_Unit_Types and the planet-specific upgrades (step 5) are not spawned.
    const bool skirmish_records = skirmish_land() || skirmish_map();
    // s78n t20 (SKIRMISH_SETUP §2.2 [H]): a land skirmish places its start forces at the spawn-point markers only. Before, a map
    // that also carries campaign markers (_MP_LAND_UTAPAU has a Defending Forces Position at (1671, 4620), next to the
    // Rebel spawn) moved side 0's anchor onto it: the Empire's start infantry stood beside the Rebel base, partly snapped
    // into a pocket between a structure footprint and a cliff that no path leaves.
    const uint8_t spawn_marked = skirmish_records ? bt_skirmish_anchors() : uint8_t{0};  // t50; skai: space skirmish map battles too
    const std::vector<size_t> dm = of_kind(kMkDefend), am = of_kind(kMkAttack);
    if (!dm.empty() && !(spawn_marked & 1u)) {
        anchor_[0] = flat(bt_markers_[dm.front()].pos);
        facing_[0] = bt_markers_[dm.front()].facing;
        // mode +0x288 record of the defender (TACTICAL_GAPS §4.2.2 item 1). a skirmish writes its
        // records from the spawn-point markers instead (bt_skirmish_anchors; TACTICAL_COMBAT §3.1.1 "other spawns").
        if (!skirmish_records) drop_facing_[0] = facing_[0];
    }
    if (!am.empty() && !(spawn_marked & 2u)) {
        static const objects::BehaviorTypeId kDummy = objects::behavior_type_id("DUMMY_GROUND_STRUCTURE");
        const objects::ObjectStore& st = mode.primary();
        bool have_block = false;
        Vec3 block{};
        if (kDummy != objects::kNoBehavior)
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.active(h) || !st.has_behavior(h, kDummy) || st.owner(h) == att) continue;
                if (types.get(st.type(h), objects::tags::Reinforcement_Prevention_Radius) == 0.0f) continue;
                block = st.position(h);
                have_block = true;
                break;
            }
        size_t best = am.front();
        float best_d = 0.0f;
        for (size_t k = 0; k < am.size(); ++k) {
            const Vec3 p = bt_markers_[am[k]].pos;
            const Vec3 ref = have_block ? block : (dm.empty() ? p : bt_markers_[dm.front()].pos);
            const float dx = p.x - ref.x, dy = p.y - ref.y, d = dx * dx + dy * dy;
            if (k == 0 || (have_block ? d > best_d : d < best_d)) {
                best = am[k];
                best_d = d;
            }
        }
        anchor_[1] = flat(bt_markers_[best].pos);
        facing_[1] = bt_markers_[best].facing;
        // the attacker's +0x288 record is written only when its start list is non-empty (record +0x28).
        if (!skirmish_records &&
            std::any_of(parts_.begin(), parts_.end(), [](const Participant& q) { return q.side == 1 && !q.reserve && !q.third; }))
            drop_facing_[1] = facing_[1];
        if (space_ && !dm.empty()) {
            const Vec3 to{bt_markers_[dm.back()].pos.x - anchor_[1].x, bt_markers_[dm.back()].pos.y - anchor_[1].y, 0.0f};
            const float len = dmath::sqrt(to.x * to.x + to.y * to.y);
            if (len > 0.0f) facing_[1] = Vec3{to.x / len, to.y / len, 0.0f};
        }
    }
    // [port] a side without its marker faces the other side's anchor.
    for (int s = 0; s < 2; ++s) {
        if (s == 0 ? !dm.empty() : !am.empty()) continue;
        if (spawn_marked & (1u << s)) continue;  // the marker's own facing
        const Vec3 d{anchor_[1 - s].x - anchor_[s].x, anchor_[1 - s].y - anchor_[s].y, 0.0f};
        const float len = dmath::sqrt(d.x * d.x + d.y * d.y);
        facing_[s] = len > 0.0f ? Vec3{d.x / len, d.y / len, 0.0f} : Vec3{s == 0 ? -1.0f : 1.0f, 0.0f, 0.0f};
    }
    const std::vector<size_t> no_marks;
    for (uint8_t side = 0; side < side_count(); ++side) {  // a skirmish map's slots 2.. are sides 2..
        // cu8l t03 (CU8K_T03_T08_T09_RE §1.1, §4 item 1; replaces cu8j's count-only second adopt): the campaign spawn
        // 0x2a00b0 (one call per side: the defender, then the attacker) registers, per galactic unit that spawned
        // something (group k, k := k + 1 wrapping at the side's marker count), each unit it creates whose own Ship_Class
        // is 0..6 (the unit made from the galactic object itself: not in the Super category) as itself (before the team
        // helper: placement skips it as a team member), then the first chunk's TEAM container when its first member's
        // Ship_Class is 0..6 (later chunks are neither registered nor placed). In space the fleet placement 0x4fbb10
        // runs at the end: the defender on the DEFENDING FORCES markers, the attacker on the ATTACKER ENTRY markers
        // (map order [M]).
        const bool placement = space_ && !cfg_.skirmish;
        const std::vector<size_t>& marks = side == 0 ? dm : side == 1 ? am : no_marks;
        std::vector<FleetEntry> reg;
        uint32_t group = 0;
        // #709: a land campaign's defender walks the Defending Forces markers (bt_door_layout). [port] Only with at least
        // one marker: a map without one keeps the rows of 6 behind its fallback anchor. The attacker's list is not read.
        const bool door_layout = !space_ && !skirmish_records && side == 0 && !dm.empty();
        size_t door_next = 0;
        bt_space_escorts(side);  // the start units' escorts join the side's start list (appended)
        for (uint32_t i = 0; i < parts_.size(); ++i)
            if (!parts_[i].reserve && !parts_[i].starbase && !parts_[i].structure && (!parts_[i].built || parts_[i].escort) &&
                parts_[i].side == side) {
                const size_t u0 = units_.size(), c0 = containers_.size();
                // skai t21 (retail Geonosis trace, frame 1 [H, trace]): a space skirmish places its start squadrons the same
                // way - both Empire TIE squadrons in rings around their spawn marker (one at the marker, 6 at r ~40, the rest
                // at r ~80), the Rebel X-Wings likewise (r ~71 / ~143) - not in the campaign rows of 6 behind the anchor.
                // [port] the space side keys on the marker being found (stats_.skirmish_marked): bt_skirmish_anchors reports
                // land sides only, since its bit also picks the marker facing and the deploy-record fallback.
                const bool marker_rings = skirmish_land() ? (spawn_marked & (1u << side)) != 0
                                                          : space_ && skirmish_map() && stats_.skirmish_marked[side];
                if (marker_rings && parts_[i].spots.empty()) {
                    // skai t07 (SKAI_T06_LAND_RUNS 2 [H, trace]): every start company stands on its slot's spawn marker (retail
                    // Utapau frame 0: the four STORMTROOPER_TEAMs within 12 of marker 93302, all 36 squads within 41), not in rows
                    // behind it. [port] The members take the free placement ring search around the marker that a script company
                    // spawn uses (script_member_spots: each member avoids every live object, the earlier companies included),
                    // facing the marker's way.
                    const Vec3 at{anchor_[side].x, anchor_[side].y, map_.terrain.present ? map_.terrain.sample_height(anchor_[side].x, anchor_[side].y) : 0.0f};
                    std::vector<Vec3> spots;
                    script_member_spots(mode, spawn_types(parts_[i]), at, dmath::atan2(facing_[side].y, facing_[side].x) * (180.0f / dmath::kPiF), spots);
                    for (const Vec3& sp : spots) parts_[i].spots.emplace_back(sp, facing_[side]);
                }
                if (door_layout && parts_[i].spots.empty()) bt_door_layout(mode, i, dm, door_next);  // #709
                deploy(mode, i, rng);
                if (!placement || units_.size() <= u0) continue;
                const uint32_t g = group;
                group = marks.empty() || group + 1 < marks.size() ? group + 1 : 0u;
                const bool team = !rules_->type(parts_[i].type).members.empty();
                for (size_t k = u0; k < units_.size(); ++k) {
                    const uint32_t t = units_[k].type;
                    if (t >= types.size()) continue;
                    const int32_t sc = types.get(t, objects::tags::Ship_Class);
                    if (sc < 0 || sc > 6) continue;
                    if (!team && (types.get(t, objects::tags::CategoryMask) & 0x40u) != 0) continue;  // CategoryMask Super [M]
                    FleetEntry e;
                    e.unit = static_cast<uint32_t>(k);
                    e.group = g;
                    reg.push_back(e);
                }
                if (containers_.size() > c0 && units_[u0].container == c0 && units_[u0].type < types.size()) {
                    const int32_t sc = types.get(units_[u0].type, objects::tags::Ship_Class);  // the head of the member list
                    if (sc >= 0 && sc <= 6) {
                        FleetEntry e;
                        e.container = static_cast<uint32_t>(c0);
                        e.group = g;
                        reg.push_back(e);
                    }
                }
            }
        if (!placement) continue;
        bt_fleet_placement(mode, rng, reg, marks);
        // §1.9: the attacker's call (arrival flag 1 in space), with In_Game_Cinematics and 0x140b27d5e: the vf82 pass.
        // [port] 0x140b27d5e (the story link's arrival option, P9 != 0) is taken as on in every battle: the Kashyyyk run
        // (no linked battle) held it, so its start value is 1 [M], and the one link that clears it (P9 = 0: the
        // _EXEC_DEMO campaign) cannot be told from that start value by the port's LinkedPresentation.
        if (side == 1 && l1_k_.in_game_cinematics) bt_fleet_arrival(mode, rng, reg);
    }
}

// #709 (0x2a1eb0 / 0x2a00b0 [H], decompile 462824-464033, 465855-465962): the land start placement of one start-list entry.
// The entry takes the next marker of the Defending Forces list (its position and yaw), and the anchor once the list
// runs out. The carrier (the entry's own object) takes the free-placement ring search 0x2a9670 at that point (radius
// 2500, marker yaw - 45). Its contents then each search from the door: the carrier's position + Exit_Door_Distance
// along marker yaw + Exit_Door_Angle_Degrees, at the door angle - 45, every member placed before the next one searches.
// [port] a TEAM company is the carrier: the container has no object of its own, so it stands on the marker point and
// only its members search (from the door). Everything faces the marker's way.
void TacticalBattle::bt_door_layout(const TacticalMode& mode, uint32_t pi, std::span<const size_t> markers, size_t& next) {
    Participant& P = parts_[pi];
    const objects::GameObjectTypes& types = catalog_->types();
    Vec3 at = anchor_[P.side], face = facing_[P.side];
    if (next < markers.size()) {
        at = bt_markers_[markers[next]].pos;
        face = bt_markers_[markers[next]].facing;
        ++next;
    }
    at.z = map_.terrain.present ? map_.terrain.sample_height(at.x, at.y) : 0.0f;
    const float yaw = dmath::atan2(face.y, face.x) * (180.0f / dmath::kPiF);
    const std::vector<uint32_t> members = spawn_types(P);
    std::vector<Vec3> spots;
    if (rules_->type(P.type).members.empty()) {
        script_member_spots(mode, members, at, yaw, spots);  // the carrier itself (no contents at a battle start)
    } else {
        float door_deg = yaw, dist = 0.0f;
        if (P.type < types.size()) {
            door_deg += types.get(P.type, objects::tags::Exit_Door_Angle_Degrees);  // ledger: consumes GameObjectType.Exit_Door_Angle_Degrees
            dist = types.get(P.type, objects::tags::Exit_Door_Distance);  // ledger: consumes GameObjectType.Exit_Door_Distance
        }
        // [M] the angle turns the marker's facing (the port's facing frame, as the ring-search yaw above).
        float sn = 0.0f, cs = 1.0f;
        dmath::sincos((door_deg - yaw) * (dmath::kPiF / 180.0f), sn, cs);
        const Vec3 dir{face.x * cs - face.y * sn, face.x * sn + face.y * cs, 0.0f};
        Vec3 door{at.x + dir.x * dist, at.y + dir.y * dist, at.z};
        if (map_.terrain.present) door.z = map_.terrain.sample_height(door.x, door.y);
        script_member_spots(mode, members, door, door_deg, spots);
    }
    for (const Vec3& sp : spots) P.spots.emplace_back(sp, face);
}

// cu8l t03 (CU8K_T03_T08_T09_RE §1.3): the cull-box half extents. [M] The type's model bounds (Space_Model_Name, else the
// other models) x Scale_Factor in the object's frame - hx along the facing (the model's -Y nose), hy across it; [port]
// without model data the movement radius both ways.
mv::fleet::HalfBox TacticalBattle::fleet_box(uint32_t type) const {
    mv::fleet::HalfBox b;
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return b;
    float sf = types.columns().scale_factor[type];
    if (!(sf > 0.0f)) sf = 1.0f;
    if (const BattleCatalog::ModelInfo* mi = catalog_->model_info(type, true, true); mi && mi->has_bounds) {
        b.hx = 0.5f * (mi->max[1] - mi->min[1]) * sf;
        b.hy = 0.5f * (mi->max[0] - mi->min[0]) * sf;
        return b;
    }
    const mv::UnitDesc d = mv::unit_desc_from_type(types, type);
    b.hx = b.hy = d.radius;
    return b;
}

// Squadron_Offsets (type +0x998: one "x, y, z" per line, list order), as (x, y).
std::vector<mv::V2> TacticalBattle::fleet_offsets(uint32_t type) const {
    std::vector<mv::V2> out;
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return out;
    const std::span<const std::string_view> toks = types.get(type, objects::tags::Squadron_Offsets);
    for (size_t i = 0; i + 1 < toks.size(); i += 3) {
        const std::string xs(ascii_trim(toks[i])), ys(ascii_trim(toks[i + 1]));
        out.push_back(mv::V2{static_cast<float>(std::strtod(xs.c_str(), nullptr)), static_cast<float>(std::strtod(ys.c_str(), nullptr))});
    }
    return out;
}

// cu8l t03 (CU8K_T03_T08_T09_RE §1.2 - §1.8, §4 items 2 / 3): per anchor (the side's markers in order) its group's
// registered objects in registration order - team members skipped, a container classed by its first member - laid out by
// mv::fleet::place_group; then per placed object in placement order: orientation := the marker's, teleport to the new
// position (own z), leave its coordinator and adopt (one int(1, FPS) when the predicate admits it: mv_adopt with leave),
// and a TEAM container's members to container + Rot(yaw) . offset with the marker's orientation (no draw).
void TacticalBattle::bt_fleet_placement(TacticalMode& mode, SimRng& rng, const std::vector<FleetEntry>& reg,
                                        const std::vector<size_t>& markers) {
    objects::ObjectStore& st = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    for (size_t a = 0; a < markers.size(); ++a) {
        const MapMarker& mk = bt_markers_[markers[a]];
        std::vector<mv::fleet::FleetObject> objs;
        std::vector<FleetEntry> refs;
        std::vector<std::vector<uint32_t>> members;  // per object: the live members (units_ indices), member order
        for (const FleetEntry& e : reg) {
            if (e.group != a) continue;
            mv::fleet::FleetObject o;
            std::vector<uint32_t> mem;
            if (e.unit != 0xFFFFFFFFu) {
                const Unit& u = units_[e.unit];
                if (u.container != 0xFFFFFFFFu || !u.alive || !st.alive(u.h)) continue;  // 0x39b1a0: team members skipped
                o.ship_class = types.get(u.type, objects::tags::Ship_Class);
                o.box = fleet_box(u.type);
            } else {
                const Container& ct = containers_[e.container];
                if (ct.removed || !st.alive(ct.h)) continue;
                for (uint32_t k = 0; k < units_.size(); ++k)
                    if (units_[k].container == e.container && units_[k].alive && st.alive(units_[k].h)) mem.push_back(k);
                if (mem.empty()) continue;
                o.team = true;
                o.ship_class = types.get(units_[mem.front()].type, objects::tags::Ship_Class);  // 0x4ec820: the first member's
                for (const uint32_t k : mem) o.members.push_back(fleet_box(units_[k].type));
                o.offsets_team = fleet_offsets(ct.type);          // team +0x50: Create_Team_Type, else the company type
                o.offsets_company = fleet_offsets(ct.squad_type); // team +0x58: the company type
                o.units_team = ct.type < types.size() ? static_cast<uint32_t>(types.get(ct.type, objects::tags::Squadron_Units).size()) : 0u;
                o.units_company =
                    ct.squad_type < types.size() ? static_cast<uint32_t>(types.get(ct.squad_type, objects::tags::Squadron_Units).size()) : 0u;
            }
            objs.push_back(std::move(o));
            refs.push_back(e);
            members.push_back(std::move(mem));
        }
        if (objs.empty()) continue;
        Vec3 face = mk.facing;
        if (face.x == 0.0f && face.y == 0.0f) face = Vec3{1.0f, 0.0f, 0.0f};
        const float yaw = mv::norm_deg(mv::heading_deg(mv::V2{face.x, face.y}));  // the anchor's yaw (+0x8c) [M: 0..360]
        const std::vector<mv::fleet::Placed> placed = mv::fleet::place_group(objs, mv::V2{mk.pos.x, mk.pos.y}, yaw);
        for (const mv::fleet::Placed& p : placed) {
            const FleetEntry& e = refs[p.index];
            if (e.unit != 0xFFFFFFFFu) {
                const Unit& u = units_[e.unit];
                const Vec3 at{p.pos.x, p.pos.y, st.position(u.h).z};
                (void)teleport(mode, u.id, at, face);
                ++stats_.fleet_placed;
                if (mv_adopt(mode, u.h, rng, true)) ++stats_.fleet_adopts;
                continue;
            }
            const Container& ct = containers_[e.container];
            st.set_position(ct.h, Vec3{p.pos.x, p.pos.y, st.position(ct.h).z});
            st.set_facing(ct.h, face);
            ++stats_.fleet_placed;
            if (mv_adopt(mode, ct.h, rng, true)) ++stats_.fleet_adopts;
            const std::vector<uint32_t>& mem = members[p.index];
            for (size_t j = 0; j < mem.size() && j < p.members.size(); ++j) {
                const Unit& m = units_[mem[j]];
                (void)teleport(mode, m.id, Vec3{p.members[j].x, p.members[j].y, st.position(m.h).z}, face);
            }
        }
        bt_used_ = true;
    }
}

// cu8l t03 (CU8K_T03_T08_T09_RE §1.9, §4 items 4 / 5): after every group is placed, per registration entry in registration
// order (placed or not), the object's LOCOMOTOR vf82(0): TeamLocomotor 0x62f800 (a TEAM container) leaves its coordinator
// and takes the movement lock - the first +1 splits and adopts: one int(1, FPS) - and calls every member's vf82 (Fighter
// 0x5cb020 / SimpleSpace: the hyperspace arrival, no draw); SimpleSpace 0x6251d0 (a ship) leaves its coordinator and
// starts the arrival (state 5, lock +1 [port: from here]), no draw; Fighter 0x5cb020: the arrival, no lock, no draw;
// Starship / Fleet / plain: nothing. The arrivals then run in arrival_service.
void TacticalBattle::bt_fleet_arrival(TacticalMode& mode, SimRng& rng, const std::vector<FleetEntry>& reg) {
    const objects::ObjectStore& st = mode.primary();
    auto token_is = [this](uint32_t type, std::string_view want) { return ascii_iequals(mv_locomotor_token(type), want); };
    auto has_rec = [this](objects::ObjectId id, uint32_t container) {
        return std::any_of(arrivals_.begin(), arrivals_.end(),
                           [&](const ArrivalRec& r) { return r.id == id && r.container == container; });
    };
    // A unit's vf82(0): SimpleSpace / Fighter start the arrival; a ship outside a team composes at its finish.
    auto arrive = [&](const Unit& u) {
        if (!u.alive || u.retreated || !st.alive(u.h)) return;
        const bool ship = token_is(u.type, "SIMPLE_SPACE_LOCOMOTOR");
        if (!ship && !token_is(u.type, "FIGHTER_LOCOMOTOR")) return;
        if (ship && movement_ && u.movable) (void)movement_->stop_and_leave(u.id);  // suspend, leave the coordinator
        if (has_rec(u.id, 0xFFFFFFFFu)) return;
        ArrivalRec r;
        r.id = u.id;
        r.timer = kArrivalState5;
        r.composes = ship && u.container == 0xFFFFFFFFu;
        arrivals_.push_back(r);
        ++stats_.fleet_arrivals;
    };
    for (const FleetEntry& e : reg) {
        if (e.unit != 0xFFFFFFFFu) {
            arrive(units_[e.unit]);
            continue;
        }
        const Container& ct = containers_[e.container];
        if (ct.removed || !st.alive(ct.h) || !token_is(static_cast<uint32_t>(st.type(ct.h)), "TEAM_LOCOMOTOR")) continue;
        // 0x62f800: leave; lock 0 -> 1 (0x3a8e50): split from any formation and adopt (the container is outside the
        // movement system: one draw when the predicate admits it).
        if (mv_adopt(mode, ct.h, rng, true)) ++stats_.fleet_lock_adopts;
        if (!has_rec(ct.id, e.container)) {
            ArrivalRec r;
            r.id = ct.id;
            r.container = e.container;
            r.composes = true;
            arrivals_.push_back(r);
        }
        for (const Unit& m : units_)
            if (m.container == e.container) arrive(m);
    }
    // Serviced in object order (ascending id): units first, then the containers.
    std::stable_sort(arrivals_.begin(), arrivals_.end(), [](const ArrivalRec& x, const ArrivalRec& y) {
        const bool cx = x.container != 0xFFFFFFFFu, cy = y.container != 0xFFFFFFFFu;
        return cx != cy ? !cx : x.id < y.id;
    });
}

bool TacticalBattle::arrival_locked(objects::ObjectId key) const {
    for (const ArrivalRec& r : arrivals_)
        if (r.id == key && (r.container != 0xFFFFFFFFu || r.composes)) return true;
    return false;
}

// the arrival timers (L1_S4_REMAINING §3.4 "Hyperspace in", CU8K_T03_T08_T09_RE §1.9 "What follows") and, #1171, the
// motion (docs/re/HYPERSPACE_IN.md [H]). [port] f (the camera's distance to the arrival line between the min / max of all
// arrivals, a presentation input) is 0.5, the value for equal distances. The hyperspace hold (P9 = 2) freezes the timers
// after the first frame's draw (0x626c80: it returns before the + 1). A ship outside a team finishes with a new coordinator holding where it is (hold_from_birth: one space
// composition at this tick's step 10; [port] an order the unit took meanwhile keeps running); a squadron container once
// none of its members' records is left (finished or gone): the same for its live members (one composition).
void TacticalBattle::arrival_service(TacticalMode& mode, SimRng& rng) {
    if (arrivals_.empty()) return;
    const objects::ObjectStore& st = mode.primary();
    const bool held = arrival_held();
    constexpr float kF = 0.5f;
    const int32_t steps = 5 * static_cast<int32_t>(4.0f * kF);
    std::vector<ArrivalRec> keep;
    keep.reserve(arrivals_.size());
    std::vector<objects::ObjectId> one;
    std::vector<uint32_t> finished;  // reinforcement participants whose unit finished its arrival this tick
    for (ArrivalRec& r : arrivals_) {
        if (r.container != 0xFFFFFFFFu) {
            keep.push_back(r);
            continue;
        }
        const Unit* u = unit_by_id(r.id);
        if (!u || !u->alive || u->retreated || !st.alive(u->h)) {
            if (r.hide35 && combat_ && combat_->has_unit(r.id)) combat_->set_flag(r.id, tc::kUnitInvulnerable, false);
            if (r.reinforce >= 0) finished.push_back(static_cast<uint32_t>(r.reinforce));
            continue;
        }
        if (r.timer == kArrivalState5) {  // 0x627590: the start point, then state 4
            arrival_start(mode, r);
            r.timer = kArrivalState4;
            keep.push_back(r);
            continue;
        }
        // 0x626c80: state 4's first frame draws the timer, then the frame goes on as any other (hold, + 1, motion).
        if (r.timer == kArrivalState4) r.timer = std::clamp(rng.range_int(1, 4) + steps, 0, 24);
        if (!r.started) arrival_start(mode, r);  // a record from an older state: start where it is
        if (held) {
            keep.push_back(r);
            continue;
        }
        if (++r.timer > 149) {
            // 0x624dc0: on the target, shown, invulnerability cleared, then the new coordinator.
            if (r.hide35 && combat_ && combat_->has_unit(r.id)) combat_->set_flag(r.id, tc::kUnitInvulnerable, false);
            (void)teleport(mode, r.id, r.target, st.facing(u->h));
            if (r.composes && movement_ && u->movable) {
                one.assign(1, r.id);
                if (movement_->hold_from_birth(one)) ++stats_.fleet_arrival_ends;
            }
            if (r.reinforce >= 0) finished.push_back(static_cast<uint32_t>(r.reinforce));
            continue;
        }
        // #1547 (docs/re/HYPERSPACE_IN.md, 0x626c80 [H]): at frame 35 a SimpleSpace reinforcement drops out of
        // hyperspace and clears its arrival INVULNERABLE flag (effect 0x4b).
        if (r.timer == 35 && r.hide35 && combat_ && combat_->has_unit(u->id))
            combat_->set_flag(u->id, tc::kUnitInvulnerable, false);
        // aud1 t05 / #1547 (docs/re/HYPERSPACE_IN.md [H]): arrival sound at timer 35 for SimpleSpace, 45 for fighters.
        const int32_t sfx_frame = !r.hide35 && ascii_iequals(mv_locomotor_token(u->type), "FIGHTER_LOCOMOTOR") ? 45 : 35;
        if (r.timer == sfx_frame)
            records_.hyperspace_sfx_.push_back({HyperspaceSfx::Kind::Arrive, u->id, u->type, st.owner(u->h), st.position(u->h)});
        // #1171: position += dir x speed[timer] (0x14049d400; 0 below 25).
        if (const float v = hyperspace_in_speed(r.timer); v > 0.0f) {
            const Vec3 p = st.position(u->h);
            (void)teleport(mode, r.id, Vec3{p.x + r.dir.x * v, p.y + r.dir.y * v, p.z + r.dir.z * v}, st.facing(u->h));
        }
        keep.push_back(r);
    }
    arrivals_.swap(keep);
    keep.clear();
    for (const uint32_t p : finished) space_reinforce_arrived(p);
    for (const ArrivalRec& r : arrivals_) {
        if (r.container == 0xFFFFFFFFu) {
            keep.push_back(r);
            continue;
        }
        bool waiting = false, any = false;
        std::vector<objects::ObjectId> live;
        for (const Unit& m : units_) {
            if (m.container != r.container || !m.alive || m.retreated) continue;
            any = true;
            if (m.movable) live.push_back(m.id);
            for (const ArrivalRec& x : arrivals_)
                waiting = waiting || (x.container == 0xFFFFFFFFu && x.id == m.id);
        }
        if (waiting) {
            keep.push_back(r);
            continue;
        }
        if (any && movement_ && !live.empty() && movement_->hold_from_birth(live)) ++stats_.fleet_arrival_ends;  // 0x630390: lock -1, new coordinator
    }
    arrivals_.swap(keep);
}

// aitac t05 (AI_TACTICAL §7.4.1 [H]): a space reinforcement (0x2bf2d0) calls the new unit's locomotor vf82(1): the
// hyperspace arrival from state 4 with the timer at 0 (no draw, unlike the start fleet's vf82(0)); the ship leaves its
// coordinator (movement-locked) until the finish at the 150th update gives it a new one holding its position, and the
// finish raises signal 0x19 for the AI's reinforce block (a squadron: from its container after the last fighter).
// [port] The arrival's hidden / INVULNERABLE window (to timer 35) is not modelled; the 0x19 record names every unit of
// the participant once none of its arrivals is left (LandingUnload with no landing object).
void TacticalBattle::space_reinforce_arrivals(TacticalMode& mode, size_t first, uint32_t participant) {
    bool any = false;
    std::vector<uint32_t> seen_containers;
    for (size_t k = first; k < units_.size(); ++k) {
        const Unit& u = units_[k];
        const std::string_view loco = mv_locomotor_token(u.type);
        const bool ship = ascii_iequals(loco, "SIMPLE_SPACE_LOCOMOTOR");
        if (!ship && !ascii_iequals(loco, "FIGHTER_LOCOMOTOR")) continue;
        if (ship && movement_ && u.movable) (void)movement_->stop_and_leave(u.id);
        // #1547 (docs/re/HYPERSPACE_IN.md, 0x6251d0 [H]): SimpleSpace reinforcement starts INVULNERABLE until timer 35.
        if (ship && combat_ && combat_->has_unit(u.id)) combat_->set_flag(u.id, tc::kUnitInvulnerable, true);
        if (u.container != 0xFFFFFFFFu && u.container < containers_.size() &&
            std::find(seen_containers.begin(), seen_containers.end(), u.container) == seen_containers.end()) {
            seen_containers.push_back(u.container);
            ArrivalRec cr;
            cr.id = containers_[u.container].id;
            cr.container = u.container;
            cr.composes = true;
            arrivals_.push_back(cr);
        }
        ArrivalRec r;
        r.id = u.id;
        r.timer = 0;
        r.composes = ship && u.container == 0xFFFFFFFFu;
        r.reinforce = static_cast<int32_t>(participant);
        r.hide35 = ship;  // vf82(1) +0x2b2 (SimpleSpace); a fighter's 0x6269f0 has no such branch
        arrival_start(mode, r);  // vf82(1): at once
        arrivals_.push_back(r);
        any = true;
    }
    if (!any) {  // nothing arrives through the state machine: the arrival SFX and 0x19 record at once
        const objects::ObjectStore& st = mode.primary();
        for (size_t k = first; k < units_.size(); ++k) {
            const Unit& u = units_[k];
            if (st.alive(u.h))
                records_.hyperspace_sfx_.push_back({HyperspaceSfx::Kind::Arrive, u.id, u.type, st.owner(u.h), st.position(u.h)});
        }
        space_reinforce_arrived(participant);
    }
}

// #1171 (0x49b680 [H]): 0 to frame 24, 750 to 34, 750 - 741.875 ease(i / 10) to 44, 8.125 to 119, then
// 8.125 - 8.125 ease(i / 30) to 149; ease(x) = 4/3 x to 0.5, else 2/3 + (x - x^2 / 2 - 0.375) 8/3. float as retail.
namespace {
struct HyperspaceInTable {
    float speed[150] = {};
    float distance = 0.0f;
    HyperspaceInTable() {
        auto ease = [](float x) {
            if (x > 0.5f) return 0.6666667f + ((((x - (x * x) / 2.0f) - 0.5f) + 0.125f) * 1.3333334f) / 0.5f;
            return x * 1.3333334f;
        };
        for (int i = 25; i < 35; ++i) speed[i] = 750.0f;
        float s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
        for (int i = 1; i <= 10; ++i) s1 += speed[34 + i] = 750.0f - ease(static_cast<float>(i) / 10.0f) * 741.875f;
        for (int i = 45; i < 120; ++i) s2 += speed[i] = 8.125f;
        for (int i = 1; i <= 30; ++i) s3 += speed[119 + i] = 8.125f - ease(static_cast<float>(i) / 30.0f) * 8.125f;
        distance = s1 + 7500.0f + s2 + s3;
    }
};
const HyperspaceInTable& hyperspace_in_table() {
    static const HyperspaceInTable t;
    return t;
}
}  // namespace

float TacticalBattle::hyperspace_in_speed(int32_t timer) {
    return timer >= 0 && timer < 150 ? hyperspace_in_table().speed[timer] : 0.0f;
}

float TacticalBattle::hyperspace_in_distance() { return hyperspace_in_table().distance; }

// #1171 (vf82(1) 0x6251d0 / state 5 0x627590, vf 0x2a0 0x42c1c0 [H]): target = where the ship is, dir = (1, 0, 0) turned
// by its yaw, the ship moved to target - D dir.
void TacticalBattle::arrival_start(TacticalMode& mode, ArrivalRec& r) {
    r.started = true;
    const objects::ObjectStore& st = mode.primary();
    const Unit* u = unit_by_id(r.id);
    if (!u || !st.alive(u->h)) return;
    const Vec3 f = st.facing(u->h);
    const Vec3 p = st.position(u->h);
    const float len = dmath::sqrt(f.x * f.x + f.y * f.y);
    r.target = p;
    r.dir = len > 0.0f ? Vec3{f.x / len, f.y / len, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    const float d = hyperspace_in_distance();
    (void)teleport(mode, r.id, Vec3{p.x - d * r.dir.x, p.y - d * r.dir.y, p.z - d * r.dir.z}, f);
}

bool TacticalBattle::arrival_hidden(objects::ObjectId id) const {
    if (!space_) return false;
    for (const ArrivalRec& r : arrivals_) {
        if (r.container != 0xFFFFFFFFu || r.id != id) continue;
        if (!r.started || r.timer < 25 || arrival_held()) return true;
        if (r.hide35) return r.timer < 35;
        if (!l1_mode_) return false;
        const objects::ObjectStore& st = l1_mode_->primary();
        const objects::ObjectHandle h = st.find(id);
        if (!st.alive(h)) return false;
        const Vec3 p = st.position(h);
        const float dx = p.x - r.target.x, dy = p.y - r.target.y, dz = p.z - r.target.z;
        return dx * dx + dy * dy + dz * dz >= 7000.0f * 7000.0f;
    }
    return false;
}

bool TacticalBattle::arrival_reveal_suspended(objects::ObjectId id) const {
    for (const ArrivalRec& r : arrivals_)
        if (r.container == 0xFFFFFFFFu && r.id == id) return r.timer >= 1 && r.timer < 120;
    return false;
}

void TacticalBattle::space_reinforce_arrived(uint32_t participant) {
    for (const ArrivalRec& r : arrivals_)
        if (r.reinforce == static_cast<int32_t>(participant)) return;
    if (participant >= parts_.size()) return;
    const Participant& p = parts_[participant];
    LandingUnload rec;
    rec.galactic_id = p.galactic_id;
    rec.owner = p.owner;
    rec.carried_type = p.type;
    for (const Unit& u : units_)
        if (u.participant == participant && u.alive && !u.retreated) rec.units.push_back(u.id);
    records_.landings_unloaded_.push_back(std::move(rec));
}

// ---- build pads: attachment bone, kill list, persistence (REMAINING_GAPS §6.5) --------------------------------------

Vec3 TacticalBattle::bt_pad_attach_point(const TacticalMode& mode, objects::ObjectHandle pad) const {
    // 0x42e280: no pad model -> the pad position; else the Tactical_Build_Attachment_Bone_Name bone (type +0xa38, skipped
    // when empty) of the pad model, bind pose [M: static pads], Scale_Factor and the pad's yaw; a missing bone -> the pad.
    const objects::ObjectStore& st = mode.primary();
    const Vec3 p = st.position(pad);
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = st.type(pad);
    if (t >= types.size()) return p;
    const std::string_view bone = ascii_trim(types.get(t, objects::tags::Tactical_Build_Attachment_Bone_Name));
    if (bone.empty()) return p;
    Vec3 out = p;
    return model_bone_point(st, pad, bone, out) > 0 ? out : p;
}

int TacticalBattle::model_bone_point(const objects::ObjectStore& st, objects::ObjectHandle h, std::string_view bone,
                                     Vec3& out) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (!st.exists(h)) return -1;
    const objects::TypeIndex t = st.type(h);
    if (t >= types.size()) return -1;
    const BattleCatalog::ModelInfo* mi = catalog_->model_info(static_cast<uint32_t>(t), space_, true);
    if (!mi) return -1;
    const int32_t b = mi->find(ascii_upper(ascii_trim(bone)));
    if (b < 0 || static_cast<size_t>(b) >= mi->bone_pos.size()) return 0;
    const Vec3 p = st.position(h);
    float s = types.columns().scale_factor[t];
    if (!(s > 0.0f)) s = 1.0f;
    const Vec3 f = st.facing(h);
    float fx = f.x, fy = f.y;
    const float len2 = fx * fx + fy * fy;
    if (!(len2 > 0.0f)) {
        fx = 1.0f;
        fy = 0.0f;
    } else {
        const float inv = 1.0f / dmath::sqrt(len2);
        fx = fx * inv;
        fy = fy * inv;
    }
    const auto& lp = mi->bone_pos[static_cast<size_t>(b)];
    const float lx = lp[0] * s, ly = lp[1] * s, lz = lp[2] * s;
    // Model space (nose -Y, left +X) -> world: X along left (-fy, fx), Y along -facing.
    out = {p.x + (-fy * lx - fx * ly), p.y + (fx * lx - fy * ly), p.z + lz};
    return 1;
}

void TacticalBattle::bt_kill_silently(TacticalMode& mode, objects::ObjectHandle h) {
    objects::ObjectStore& st = mode.primary();
    if (!st.alive(h)) return;
    const objects::ObjectId id = st.id(h);
    if (Unit* u = unit_by_id(id); u && u->alive && !u->retreated) {
        remove_unit(mode, *u, RemovalCause::SilentKill);  // #820
        return;
    }
    rm_note(id, RemovalStep::Destroy);
    mode.destroy(h);
}

void TacticalBattle::bt_pad_restore(TacticalMode& mode) {
    // AI_GALACTIC_TOKENS §9.4 recreate 0x42d8b0 (from the pad's setup vf13 0x42df80): campaign only (not a skirmish), not
    // while a save is loaded (pad_restore_ false), with the battle planet's list; the sandbox gate (state 9) does NOT apply
    // and Tactically_Built_Child_Object_Persists is not tested. Per pad (store order): the LAST record whose x and y equal
    // the pad's own x and y exactly (0x4b7c00) gives the finished type and the owner; that type is created at once for the
    // record's owner at the pad's build point (0x42e280) with the pad's facing, at full health (no UC phase, no cost), and
    // takes the pad's child slot. No match, an unknown type or owner -1: nothing (the record stays).
    // [port] an owner that is not a player of this battle's galaxy, or a type the battle tables cannot hold: nothing. The
    // pad's +0x3CB byte is not copied; the pad's owner is never changed (§9.11, below).
    // #334 t03 (0x42df80 [H], read 2026-11-25): then, outside a skirmish (the skirmish base is bt_skirmish_base), a pad that
    // is still empty and holds a map-saved pre-placed type (pad data +0x18: the map's 0x476/1 mini 2) builds it for the PAD's
    // owner (+0x58) - no Respects_Skirmish_Pre_Build_Bases_Option test outside a skirmish. Shipped campaign maps carry them:
    // the story maps' turrets, bacta tanks, repair facilities and sensor nodes (EM02, RM06, RM09, UM06, UM07, UM11), TM06's
    // two bases, _LAND_PLANET_TATOOINE_02, the Felucia tutorial, two space maps' defense satellites. The parent link
    // (0x3a8f80: obj +0x2b0 = the pad) re-derives no capture record, so no capture grant follows. [port, tier 1 gap shared
    // with the skirmish base] The pad is not revealed to every player (0x3a51e0); its +0x3CB byte is not copied.
    std::vector<PreplacedPad> preplaced = std::move(map_preplaced_);
    map_preplaced_.clear();
    if (!pad_restore_ || cfg_.skirmish || !combat_) return;
    const bool restore = pad_records_ && !pad_records_->empty();
    if (!restore && preplaced.empty()) return;
    static const objects::BehaviorTypeId kPad = objects::behavior_type_id("TACTICAL_BUILD_OBJECTS");
    if (kPad == objects::kNoBehavior) return;
    objects::ObjectStore& st = mode.primary();
    std::vector<objects::ObjectHandle> pads;
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.active(h) && st.has_behavior(h, kPad)) pads.push_back(h);
    const auto preplace = [&](objects::ObjectHandle ph) {
        const objects::ObjectId pid = st.id(ph);
        const auto it = std::lower_bound(preplaced.begin(), preplaced.end(), pid,
                                         [](const PreplacedPad& e, objects::ObjectId v) { return e.pad < v; });
        if (it == preplaced.end() || it->pad != pid || pad_contents(pid) != objects::kNoObjectId) return;
        // the map load keeps only placements of a player of this battle (owner_drops), so the pad's owner is one
        if (bt_pad_prebuild(mode, ph, it->type, st.owner(ph)) != objects::kNone) ++stats_.pad_preplaced;
    };
    for (const objects::ObjectHandle ph : pads) {
        if (!restore) {
            preplace(ph);
            continue;
        }
        if (pad_contents(st.id(ph)) != objects::kNoObjectId) continue;  // [port] already holds a child
        const Vec3 pp = st.position(ph);
        const PadRecord* rec = nullptr;
        for (const PadRecord& r : *pad_records_)
            if (r.x == pp.x && r.y == pp.y) rec = &r;
        if (!rec || rec->type >= catalog_->types().size() || rec->owner < 0 || !bt_owner_valid(rec->owner) ||
            std::find(types_used_.begin(), types_used_.end(), rec->type) == types_used_.end()) {  // not in the tables
            preplace(ph);
            continue;
        }
        objects::SpawnParams sp;
        sp.type = static_cast<objects::TypeIndex>(rec->type);
        sp.owner = rec->owner;
        sp.position = bt_pad_attach_point(mode, ph);
        sp.facing = st.facing(ph);
        const objects::ObjectHandle bh = mode.spawn(sp);
        if (!st.alive(bh)) continue;
        hg_spawn_off_ = skirmish_land() || skirmish_map();  // bkg3 b0028: a pre-built structure copies the pad's byte
        bt_adopt_built(mode, bh, rec->owner, 1.0f, bt_rng_);
        hg_spawn_off_ = false;
        PadState* s = pad_state(st.id(ph), true);
        pads_mode_ = &mode;
        s->built = st.id(bh);
        s->built_type = sp.type;
        // q6 t19 (AI_GALACTIC_TOKENS §9.11): the child slot is filled first, so 0x501050(capture, -1, -1) re-derives the
        // controller by rule (a) = the pad's CURRENT owner: the pad keeps its owner (a defender turret may stand on a
        // Neutral pad) and only the capture record (controller +0x08, progress) is refreshed. The recreate does not register
        // the pad as a listener of the object's signal 0x28 (the port's pad state polls the child's death either way).
        s4_capture_grant(mode, st.id(ph), st.owner(ph));
        bt_used_ = true;
        ++stats_.pad_restored;
    }
}

objects::TypeIndex TacticalBattle::bt_pad_prebuild(TacticalMode& mode, objects::ObjectHandle ph, objects::TypeIndex type, int32_t owner) {
    const objects::GameObjectTypes& types = catalog_->types();
    objects::ObjectStore& st = mode.primary();
    objects::TypeIndex ft = type;  // 0x370320(type, 0x2a): an under-construction type -> +0x9f0 Tactical_Buildable_Constructed
    if (uc_behavior() != objects::kNoBehavior && types.has_behavior(type, objects::BehaviorSet::Union, uc_behavior()))
        ft = types.resolve_name(types.get(type, objects::tags::Tactical_Buildable_Constructed));
    if (ft == objects::kNone || ft >= types.size() ||
        std::find(types_used_.begin(), types_used_.end(), static_cast<uint32_t>(ft)) == types_used_.end())
        return objects::kNone;
    objects::SpawnParams sp;
    sp.type = ft;
    sp.owner = owner;
    sp.position = bt_pad_attach_point(mode, ph);
    sp.position.z += 0.1f;
    sp.facing = st.facing(ph);
    const objects::ObjectHandle bh = mode.spawn(sp);
    if (!st.alive(bh)) return objects::kNone;
    hg_spawn_off_ = skirmish_land() || skirmish_map();  // bkg3 b0028: copied from the pad
    bt_adopt_built(mode, bh, owner, 1.0f, bt_rng_);
    hg_spawn_off_ = false;
    PadState* s = pad_state(st.id(ph), true);
    pads_mode_ = &mode;
    s->built = st.id(bh);
    s->built_type = ft;
    bt_used_ = true;
    return ft;
}

// ---- land skirmish base (t50) ---------------------------------------------------------------------------------------

int32_t TacticalBattle::skirmish_slot_player(int32_t slot) const {
    if (!cfg_.skirmish_slots.empty()) {  // the host's slot list
        if (slot < 0 || slot >= skirmish_slot_count()) return -1;
        const int32_t p = cfg_.skirmish_slots[static_cast<size_t>(slot)].player;
        return p >= 0 && bt_owner_valid(p) ? p : -1;
    }
    // [M] a skirmish's slots are its two battle sides' players in ascending player order (the host builds the galaxy with
    // the human first; the headless runs with the first AI first), so slot 0 / 1 = "Player_0" / "Team_00" and "Player_1" / "Team_01".
    int32_t ids[2] = {req_.info.defender, req_.info.attacker};
    if (ids[0] > ids[1]) std::swap(ids[0], ids[1]);
    int32_t out[2] = {-1, -1};
    int32_t n = 0;
    for (const int32_t v : ids)
        if (v >= 0 && bt_owner_valid(v) && (n == 0 || out[n - 1] != v)) out[n++] = v;
    return slot >= 0 && slot < n ? out[slot] : -1;
}

int32_t TacticalBattle::skirmish_slot_count() const {
    if (!cfg_.skirmish_slots.empty()) return static_cast<int32_t>(std::min<size_t>(cfg_.skirmish_slots.size(), kMaxSides));
    return 2;
}

int32_t TacticalBattle::skirmish_slot_of(int32_t player) const {
    if (player < 0) return -1;
    for (int32_t s = 0; s < skirmish_slot_count(); ++s)
        if (skirmish_slot_player(s) == player) return s;
    return -1;
}

int32_t TacticalBattle::skirmish_team(int32_t player) const {
    const int32_t s = skirmish_slot_of(player);
    return s >= 0 && !cfg_.skirmish_slots.empty() ? cfg_.skirmish_slots[static_cast<size_t>(s)].team : -1;
}

uint8_t TacticalBattle::side_count() const {
    return skirmish_map() ? static_cast<uint8_t>(std::max(2, skirmish_slot_count())) : uint8_t{2};
}

uint8_t TacticalBattle::owner_side(int32_t owner) const {
    if (owner == req_.info.defender) return 0;
    // The slot list as configured (the constructor assigns sides before the battle's player count is known).
    if (skirmish_map() && owner >= 0)
        for (size_t s = 2; s < cfg_.skirmish_slots.size() && s < kMaxSides; ++s)
            if (cfg_.skirmish_slots[s].player == owner) return static_cast<uint8_t>(s);
    return 1;
}

float TacticalBattle::skirmish_land_unit_cap(int32_t player) const {
    if (!galaxy_ || player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return -1.0f;
    int32_t count = 0;
    for (int32_t slot = 0; slot < skirmish_slot_count(); ++slot) count += skirmish_slot_player(slot) >= 0 ? 1 : 0;
    return rules_->faction(galaxy_->players()[static_cast<size_t>(player)].faction).unit_cap_for_players(static_cast<float>(count));
}

objects::TypeIndex TacticalBattle::bt_skirmish_preplaced(const objects::ObjectStore& st, objects::ObjectHandle ph) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (!st.active(ph) || !st.has_behavior(ph, pad_behavior()) ||
        !types.get(st.type(ph), objects::tags::Respects_Skirmish_Pre_Build_Bases_Option))
        return objects::kNone;
    const int32_t owner = st.owner(ph);
    if (owner < 0 || skirmish_slot_of(owner) < 0) return objects::kNone;  // every slot
    if (pad_contents(st.id(ph)) != objects::kNoObjectId) return objects::kNone;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(owner)].faction;
    if (f >= galaxy_->rules().factions.size()) return objects::kNone;
    const std::string& faction = galaxy_->rules().factions[f].name;
    objects::TypeIndex uc = objects::kNone;
    bool in_row = false;
    for (const std::string_view tok : types.get(st.type(ph), buildable_list_tag())) {
        const objects::TypeIndex x = types.raw().find(tok);
        if (x == objects::kNone || x >= types.size()) {
            in_row = iequal_trim(tok, faction);
            continue;
        }
        if (in_row && uc == objects::kNone && types.has_behavior(x, objects::BehaviorSet::Union, uc_behavior())) uc = x;
    }
    return uc;
}

void TacticalBattle::bt_skirmish_pad_sell(const objects::ObjectStore& st) {
    // tru3 t06 (SKIRMISH_SETUP 2.6, ABILITIES_HARDPOINTS §4.15 "Build pads" [H]): pad vf13 0x42df80 in a skirmish whose
    // pre-built-bases option (flag 0x8) is off plays Pad_Sell (0x75; 0xFFFF, one-shot, blend 0, speed 1) on each empty pad
    // that holds a pre-placed type, instead of building it. [port] The pads' AnimWorld rows exist from the first tick
    // (not at map load), so the battle plays it in the first tick's animation service (r3h [port] (5): index 0). The pads
    // are found again here (stateless: a save loaded before the first tick plays it as the unbroken run does).
    if (frame_ != 1 || !skirmish_land() || !cfg_.skirmish_options.set || cfg_.skirmish_options.prebuilt_base) return;
    if (pad_behavior() == objects::kNoBehavior || uc_behavior() == objects::kNoBehavior) return;
    for (const objects::ObjectHandle ph : st.all_objects())
        if (bt_skirmish_preplaced(st, ph) != objects::kNone) {
            play_battle_clip(st.id(ph), 0x75, false, 1.0f, 0.0f);
        }
}

void TacticalBattle::bt_skirmish_base(TacticalMode& mode) {
    // SKIRMISH_SETUP 2.6 [H]: pad vf13 0x42df80 creates the pad's map-saved pre-placed type (data pack +0x18) for the pad owner at
    // the build bone with the pad orientation (an under-construction type -> its Tactical_Buildable_Constructed), in skirmish only
    // with the pre-built-bases option (MP_Default_Pre_Built_Base, shipped yes) and the pad type's
    // Respects_Skirmish_Pre_Build_Bases_Option (+0xe5, default true). skai t08 (SKAI_T06_LAND_RUNS 2, retail Utapau frame 0):
    // every pad of each slot starts built (Command Center, Barracks, Light / Heavy Vehicle Factory, Research Facility, Base
    // Shield, both Turbolaser Towers, Communications Array, Power Generator); the five <FACTION>_BUILD_PAD of a slot (the only
    // types with the flag false) and every Neutral pad start empty. [port] The pre-placed type itself is not decoded from the
    // map: an owned slot pad whose type respects the option gets the first under-construction type of its owner's faction row
    // (the same structure for every shipped base pad).
    if (!skirmish_land() || !combat_ || pad_behavior() == objects::kNoBehavior || uc_behavior() == objects::kNoBehavior) return;
    const objects::GameObjectTypes& types = catalog_->types();
    objects::ObjectStore& st = mode.primary();
    std::vector<objects::ObjectHandle> pads;
    // the option flag 0x8 off (BattleConfig::skirmish_options) - no pad pre-builds (every skirmish pad respects it or
    // is skipped here); those pads play Pad_Sell instead (bt_skirmish_pad_sell, at the first tick).
    const bool prebuild = !cfg_.skirmish_options.set || cfg_.skirmish_options.prebuilt_base;
    for (const objects::ObjectHandle h : st.all_objects())
        if (prebuild && st.active(h) && st.has_behavior(h, pad_behavior()) && types.get(st.type(h), objects::tags::Respects_Skirmish_Pre_Build_Bases_Option))
            pads.push_back(h);
    for (const objects::ObjectHandle ph : pads) {
        const int32_t owner = st.owner(ph);
        const objects::TypeIndex uc = bt_skirmish_preplaced(st, ph);
        if (uc == objects::kNone || bt_pad_prebuild(mode, ph, uc, owner) == objects::kNone) continue;
        const objects::ObjectHandle bh = st.find(pad_contents(st.id(ph)));
        // skai t15 (SKAI_T15_TARGET_CHOICE Q5 [H]): the pad pre-builds its structure (0x42df80 -> 0x4f5950) before the
        // skirmish start deletes and rebuilds the threat grid (0xeed80: 0x365540 / 0x3b86f0), and UNIT_AI registers once,
        // so the structure stays out of every AI owner list (force sums, DistanceToNearest, Find_Nearest) all battle; its
        // cells are projected again at its first service [M]. Structures built later register normally.
        if (st.alive(bh)) st.set_flag(bh, objects::kFlagNoAiOwnerList);
        ++stats_.skirmish_prebuilt;
    }
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.active(h) && st.has_behavior(h, pad_behavior()) &&
            skirmish_slot_of(st.owner(h)) >= 0)
            ++stats_.skirmish_pads;
}

uint8_t TacticalBattle::bt_skirmish_anchors() {
    // t50 [M]: a land skirmish side starts at its slot's map marker: "Player_<slot>_Spawn_Point_Marker" owned by the slot's player
    // (the explicit-faction MP maps carry one per faction and slot), else "Team_0<slot>_Spawn_Point_Marker" /
    // "Team_0<slot>_Base_Position_Marker" (the team maps; the first in map order). No marker: the fallback anchor stays.
    if (!skirmish_land() && !skirmish_map()) return 0;
    const objects::GameObjectTypes& types = catalog_->types();
    uint8_t found = 0;
    for (uint8_t side = 0; side < side_count(); ++side) {  // every slot
        const int32_t player = side_player(side);
        const int32_t slot = skirmish_slot_of(player);
        if (slot < 0) continue;
        // skm2 t02 (SKIRMISH_SETUP §2.2 team game, TACTICAL_GAPS §4.2.2): the team markers are the slot's team's (tt = the
        // team, else the slot), and a team's k-th slot (k = its index among the team's slots) takes the k-th match.
        const int32_t team = skirmish_team(player) >= 0 ? skirmish_team(player) : slot;
        int32_t k_in_team = 0;
        for (int32_t s = 0; s < slot; ++s) {
            const int32_t ps = skirmish_slot_player(s);
            k_in_team += ps >= 0 && (skirmish_team(ps) >= 0 ? skirmish_team(ps) : s) == team ? 1 : 0;
        }
        char tt[8];
        std::snprintf(tt, sizeof tt, "%02d", static_cast<int>(team));
        // skm2 t02 (TACTICAL_GAPS §4.2.2, 0x2a4fc0): with the slot list, a free-for-all game (no +0xb5) takes PLAYER_<k>, k = the
        // slot's index among the slots of its faction, owned by a player of that faction; a team game only TEAM_tt markers.
        // [port] either falls back to the next kind when the map has none (no slot list: the two-slot order as before).
        const bool slots = !cfg_.skirmish_slots.empty();
        const bool team_game = slots && cfg_.skirmish_team_game;
        const auto& gps = galaxy_->players();
        const uint32_t faction = static_cast<size_t>(player) < gps.size() ? gps[static_cast<size_t>(player)].faction : galactic::kNoIndex;
        int32_t k_in_faction = 0;
        for (int32_t s = 0; s < slot; ++s) {
            const int32_t ps = skirmish_slot_player(s);
            k_in_faction += ps >= 0 && static_cast<size_t>(ps) < gps.size() && gps[static_cast<size_t>(ps)].faction == faction ? 1 : 0;
        }
        const auto owner_faction = [&gps](int32_t o) {
            return o >= 0 && static_cast<size_t>(o) < gps.size() ? gps[static_cast<size_t>(o)].faction : galactic::kNoIndex;
        };
        const std::string player_marker = "Player_" + std::to_string(slots ? k_in_faction : slot) + "_Spawn_Point_Marker";
        const std::string team_spawn = std::string("Team_") + tt + "_Spawn_Point_Marker";
        const std::string team_base = std::string("Team_") + tt + "_Base_Position_Marker";
        const MapMarker* pick = nullptr;
        // skai t07 (SKAI_T06_LAND_RUNS 2 [H, trace]: retail Utapau puts both start companies of a slot on the LAST of its three
        // TEAM_tt_SPAWN_POINT_MARKERs in id order, 93302 / 93300) [M: why the last]. Land takes the last match in map order
        // (the port's ids follow it); [port] a space skirmish keeps the first (its retail-checked station / fleet layout).
        // skm2 t02 [port]: the team's k-th slot steps k matches back from that one (land) or on from it (space), wrapping.
        std::vector<const MapMarker*> matches;
        for (const std::string* want : {&player_marker, &team_spawn, &team_base}) {
            matches.clear();
            for (const MapMarker& m : bt_markers_) {
                if (m.type == objects::kNone || m.type >= types.size()) continue;
                if (!iequal_trim(types.name(m.type), *want)) continue;
                if (want == &player_marker && (team_game || (slots ? owner_faction(m.owner) != faction : m.owner != player))) continue;
                matches.push_back(&m);
            }
            if (matches.empty()) continue;
            const size_t k = want == &player_marker ? 0u : static_cast<size_t>(k_in_team) % matches.size();
            pick = space_ ? matches[k] : matches[matches.size() - 1 - k];
            break;
        }
        if (pick) {
            anchor_[side] = Vec3{pick->pos.x, pick->pos.y, 0.0f};
            // s78i t02 (TACTICAL_COMBAT §3.1.1 "other spawns", Creating_Starting_Forces_For_Skirmish): the side's mode
            // +0x288 record = that spawn marker's facing; no marker -> the record stays zero (yaw 0).
            drop_facing_[side] = pick->facing;
            // s78n t20 (SKIRMISH_SETUP §2.2 [H]: each start company is placed at the spawn marker "with the marker
            // orientation"): on land the start rows (slot_position) face the marker's way.
            // [port] land only: a space skirmish keeps the older anchors (its station / fleet placement reads them, and the
            // retail-checked space parity scenario depends on it).
            if (!space_) {
                facing_[side] = pick->facing;
                found = static_cast<uint8_t>(found | (1u << side));
            } else if (side >= 2) {
                // skm2 t02 [port]: a space slot 2.. (no older anchor rule) faces the playable box's centre from its marker.
                float mn[2], mx[2];
                if (map_.playable_box(mn, mx)) {
                    const float dx = 0.5f * (mn[0] + mx[0]) - anchor_[side].x, dy = 0.5f * (mn[1] + mx[1]) - anchor_[side].y;
                    const float len = dmath::sqrt(dx * dx + dy * dy);
                    if (len > 0.0f) facing_[side] = Vec3{dx / len, dy / len, 0.0f};
                }
            }
            stats_.skirmish_marked[side] = true;
            stats_.skirmish_marker[side] = anchor_[side];
        }
    }
    return found;
}

void TacticalBattle::bt_shield_stamps(const TacticalMode& mode) {
    if (space_ || !movement_) return;
    static const objects::BehaviorTypeId kBaseShield = objects::behavior_type_id("BASE_SHIELD");
    if (kBaseShield == objects::kNoBehavior) return;
    const objects::ObjectStore& st = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    mv::PassabilityGrid& grid = movement_->grid();
    // tru1 t02 (TRU1_A_RE_ANSWERS A1, Set_State 0x56b540): the disc is stamped while the shield is on.
    auto on = [&](objects::ObjectId id) { return !combat_ || !combat_->has_unit(id) || combat_->base_shield_active(id); };
    // Gone or off: unstamp (ascending id).
    std::erase_if(bt_shields_, [&](objects::ObjectId id) {
        if (st.alive(st.find(id)) && on(id)) return false;
        grid.unstamp_secondary(id);
        return true;
    });
    // New: the store's object list order, inserted sorted.
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.active(h) || !st.has_behavior(h, kBaseShield)) continue;
        const float r = types.get(st.type(h), objects::tags::Base_Shield_Radius);
        // MOVEMENT §1.1 step 3: the occupant's SecondaryOccupationPassability (+0x1694; shipped "Shield" on the 740-radius
        // generators) over the shield radius [inferred footprint]. Types without the field are no secondary occupants.
        const auto bits = static_cast<uint32_t>(types.get(st.type(h), objects::tags::SecondaryOccupationPassability));
        if (!(r > 0.0f) || bits == 0) continue;
        const objects::ObjectId id = st.id(h);
        if (!on(id)) continue;
        const auto it = std::lower_bound(bt_shields_.begin(), bt_shields_.end(), id);
        if (it != bt_shields_.end() && *it == id) continue;
        const Vec3 c = st.position(h);
        grid.stamp_secondary_circle(id, mv::V2{c.x, c.y}, r, bits);
        bt_shields_.insert(it, id);
    }
}

void TacticalBattle::bt_hash(StateHasher& h) const {
    h.boolean(bt_raid_);
    h.i32(bt_lead_);
    h.boolean(bt_sw_killed_);
    h.u32(bt_attrition_kills_);
    h.u32(static_cast<uint32_t>(bt_ramps_.size()));
    for (const UcRamp& r : bt_ramps_) {
        h.i32(r.id);
        h.f32(r.rate);
    }
    h.u32(static_cast<uint32_t>(parts_.size()));
    for (const Participant& p : parts_) {
        h.boolean(p.built);
        h.boolean(p.reserve);
        h.boolean(p.map);       // REMAINING_GAPS §3
        h.boolean(p.unplaced);
    }
}

}  // namespace alamo::sim
