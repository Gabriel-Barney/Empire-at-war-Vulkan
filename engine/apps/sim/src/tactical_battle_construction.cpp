#include "tactical_battle_host_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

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
                for (const auto& [mt, n] : ti.members) {
                    use(mt);
                    if (space) use(rules.type(mt).unique_space_unit);
                }
                if (space) use(ti.space_transport);  // #2147; kNoIndex is no type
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
    const size_t before = tables_state_.types_used.size();
    auto use = [this](uint32_t t) {
        if (std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), t) == tables_state_.types_used.end()) tables_state_.types_used.push_back(t);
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
        for (const uint32_t t : pads_.setup_types(types.size()))
            if (t < types.size()) use(t);
    }
    if (tables_state_.types_used.size() != before) tables_extend();
}

// ---- pad objects as battle units -----------------------------------------------------------------------------------

uint32_t TacticalBattle::bt_adopt_built(TacticalMode& mode, objects::ObjectHandle h, int32_t owner, float health_fraction, SimRng* rng,
                                        bool map, uint32_t container) {
    objects::ObjectStore& st = mode.primary();
    if (!st.alive(h) || !abilities_ || !rng) return 0xFFFFFFFFu;
    const uint32_t t = static_cast<uint32_t>(st.type(h));
    if (std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), t) == tables_state_.types_used.end()) return 0xFFFFFFFFu;  // not in the tables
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
    const bool member = container < teams_.containers.size();  // OI host: a wingman joining a team
    u.movable = (map || member) && mode.movable(h);  // pad objects are structures [port: never given to MovementSystem]
    bool leader = false;  // the first member of an empty team leads it (bt_spawn_company's rule)
    if (member) {
        u.container = container;
        leader = teams_.containers[container].alive == 0;
        ++teams_.containers[container].alive;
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
        arrival_note(md.id, ArrivalStep::Movement, md.owner);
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
        cs.team = static_cast<uint32_t>(teams_.containers[container].id);
        cs.team_leader = leader;
    }
    if (member && space_) cs.damage_team = static_cast<uint32_t>(teams_.containers[container].id);  // s78g t06 (see deploy)
    arrival_note(cs.id, ArrivalStep::Abilities, cs.owner);
    abilities_->add_unit(cs, cs.desc, frame_, *rng, member ? teams_.containers[container].id : tc::kNoObject);
    arrival_note(u.id, ArrivalStep::Range);
    u.range = combat_->attack_range(u.id);
    const auto it = std::lower_bound(units_.begin(), units_.end(), u.id, [](const Unit& a, objects::ObjectId v) { return a.id < v; });
    const Unit& placed = *units_.insert(it, u);
    arrival_note(u.id, ArrivalStep::Hangar);
    hg_adopt(placed, *rng);  // hangars: engine mode enter, SPAWN_SQUADRON add_carrier (attach order)
    ++stats_.spawned;
    arrival_note(u.id, ArrivalStep::Garrison);
    s4_register(mode, placed);
    arrival_note(u.id, ArrivalStep::SpecialWeapons);
    l1_register(mode, placed.h, static_cast<int32_t>(placed.type));
    bt_.used = true;
    return pi;
}

void TacticalBattle::bt_pad_health() {
    size_t w = 0;
    for (size_t i = 0; i < bt_.ramps.size(); ++i) {
        const UcRamp r = bt_.ramps[i];
        const Unit* u = unit_by_id(r.id);
        if (!u || !u->alive || !combat_->has_unit(r.id) || !combat_->alive(r.id)) continue;
        const float mh = combat_->max_health(r.id);
        combat_->set_health(r.id, std::min(mh, combat_->health(r.id) + r.rate));  // vf6: health += rate
        bt_.ramps[w++] = r;
    }
    bt_.ramps.resize(w);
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
    if (r != cmd::RejectReason::None && callbacks_.credits_add) {
        if (const float base = build_cost(type); base > 0.0f) callbacks_.credits_add(static_cast<int32_t>(player), base);
    }
    return r;
}

cmd::RejectReason TacticalBattle::tactical_build(TacticalMode& mode, uint8_t player, objects::ObjectId pad, objects::TypeIndex type,
                                                 SimRng& rng, bool ai) {
    using R = cmd::RejectReason;
    if (finished_ || !combat_) return R::NotAllowed;
    bt_.rng = &rng;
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
        const float have = callbacks_.credits_get ? callbacks_.credits_get(static_cast<int32_t>(player)) : 0.0f;
        if (cost > have) return R::CannotAfford;
        if (cost > 0.0f && callbacks_.credits_add) callbacks_.credits_add(static_cast<int32_t>(player), -cost);  // execute 0x5d78a0: charge 1
    }
    pads_.set_build_sound(true);  // a command start plays the builder's line (presentation feed only)
    const int32_t started = pad_build(mode, pad, type, false, static_cast<int32_t>(player));
    pads_.set_build_sound(false);
    return started == 1 ? R::None : R::NotAllowed;
}

cmd::RejectReason TacticalBattle::tactical_sell(TacticalMode& mode, uint8_t player, objects::ObjectId object) {
    using R = cmd::RejectReason;
    if (finished_) return R::NotAllowed;
    objects::ObjectStore& st = mode.primary();
    PadState* s = pads_.find_by_child(object);
    const objects::ObjectHandle h = st.find(object);
    if (!s || !st.alive(h)) return R::InvalidUnit;
    if (st.owner(h) != static_cast<int32_t>(player)) return R::NotOwner;
    if (s->locked) return R::NotAllowed;  // silently refused while locked (the only reader of the lock)
    const objects::TypeIndex bt = st.type(h);
    const objects::ObjectHandle ph = st.find(s->pad);
    const float refund = pad_sell_refund(st, *s, bt);
    if (refund > 0.0f && callbacks_.credits_add) callbacks_.credits_add(static_cast<int32_t>(player), refund);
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
    if (finished_) return std::nullopt;
    const PadState* s = pads_.find_by_child(object);
    if (!s) return std::nullopt;
    const objects::ObjectHandle h = st.find(object);
    if (!st.alive(h) || st.owner(h) != static_cast<int32_t>(player) || !st.has_behavior(h, objects::beh::TacticalSell))
        return std::nullopt;
    return static_cast<int32_t>(pad_sell_refund(st, *s, st.type(h)));
}

// ---- HIJACK reserve ------------------------------------------------------------------------------------------------

bool TacticalBattle::can_add_reserve(uint32_t galactic_type) const {
    Participant p;
    p.type = galactic_type;
    for (const uint32_t t : spawn_types(p))
        if (std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), t) == tables_state_.types_used.end()) return false;
    if (!rules_->type(galactic_type).members.empty() &&
        std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), galactic_type) == tables_state_.types_used.end())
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
    bt_.used = true;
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
    bt_.used = true;
    key = p.galactic_id;
    return true;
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
    // while a save is loaded (pads_.restore false), with the battle planet's list; the sandbox gate (state 9) does NOT apply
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
    std::vector<PreplacedPad> preplaced = std::move(map_state_.map_preplaced);
    map_state_.map_preplaced.clear();
    if (!pads_.restoring() || cfg_.skirmish || !combat_) return;
    const auto children = pads_.saved_children();
    if (children.empty() && preplaced.empty()) return;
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
        if (children.empty()) {
            preplace(ph);
            continue;
        }
        if (pad_contents(st.id(ph)) != objects::kNoObjectId) continue;  // [port] already holds a child
        const Vec3 pp = st.position(ph);
        const PadRecord* rec = nullptr;
        for (const PadRecord& r : children)
            if (r.x == pp.x && r.y == pp.y) rec = &r;
        if (!rec || rec->type >= catalog_->types().size() || rec->owner < 0 || !bt_owner_valid(rec->owner) ||
            std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), rec->type) == tables_state_.types_used.end()) {  // not in the tables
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
        hangar_runtime_.hg_spawn_off = skirmish_land() || skirmish_map();  // bkg3 b0028: a pre-built structure copies the pad's byte
        bt_adopt_built(mode, bh, rec->owner, 1.0f, bt_.rng);
        hangar_runtime_.hg_spawn_off = false;
        PadState* s = pad_state(st.id(ph), true);
        pads_.bind_mode(mode);
        s->built = st.id(bh);
        s->built_type = sp.type;
        // q6 t19 (AI_GALACTIC_TOKENS §9.11): the child slot is filled first, so 0x501050(capture, -1, -1) re-derives the
        // controller by rule (a) = the pad's CURRENT owner: the pad keeps its owner (a defender turret may stand on a
        // Neutral pad) and only the capture record (controller +0x08, progress) is refreshed. The recreate does not register
        // the pad as a listener of the object's signal 0x28 (the port's pad state polls the child's death either way).
        s4_capture_grant(mode, st.id(ph), st.owner(ph));
        bt_.used = true;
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
        std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), static_cast<uint32_t>(ft)) == tables_state_.types_used.end())
        return objects::kNone;
    objects::SpawnParams sp;
    sp.type = ft;
    sp.owner = owner;
    sp.position = bt_pad_attach_point(mode, ph);
    sp.position.z += 0.1f;
    sp.facing = st.facing(ph);
    const objects::ObjectHandle bh = mode.spawn(sp);
    if (!st.alive(bh)) return objects::kNone;
    hangar_runtime_.hg_spawn_off = skirmish_land() || skirmish_map();  // bkg3 b0028: copied from the pad
    bt_adopt_built(mode, bh, owner, 1.0f, bt_.rng);
    hangar_runtime_.hg_spawn_off = false;
    PadState* s = pad_state(st.id(ph), true);
    pads_.bind_mode(mode);
    s->built = st.id(bh);
    s->built_type = ft;
    bt_.used = true;
    return ft;
}

}  // namespace alamo::sim
