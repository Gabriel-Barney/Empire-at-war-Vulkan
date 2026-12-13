// tactical_battle: part 3 (bo3 t03 split; shared code in tactical_battle_internal.hpp).
#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/sim/hit_particle_pose.hpp"

namespace alamo::sim {
void TacticalBattle::feed_fighter_target(const Unit& u, const objects::ObjectStore& store) {
    mv::ObjectId addr = u.id;
    if (u.container < teams_.containers.size()) {
        const objects::ObjectId cid = teams_.containers[u.container].id;
        if (const mv::FighterSquad* s = movement_->fighter_squad(cid)) {
            if (s->members.empty() || s->members.front() != u.id) return;
            addr = cid;
        }
    }
    const auto live = [&](objects::ObjectId id) -> const Unit* {
        const Unit* x = id != objects::kNoObjectId ? unit_by_id(id) : nullptr;
        return x && x->alive && !x->retreated && store.alive(x->h) && combat_->has_unit(x->id) ? x : nullptr;
    };
    const int32_t me = store.owner(u.h);
    FighterTargetInputs in;
    if (live(combat_->ordered_target(u.id))) in.ordered = combat_->ordered_target(u.id);
    in.pushed = fighter_push(u, addr == u.id ? fighter_key(u) : addr, store);
    if (const Unit* g = live(combat_->attack_goal(u.id))) {
        in.goal = g->id;
        in.goal_hostile = combat_->is_enemy(me, store.owner(g->h));
    }
    mv::FighterTarget ft;
    const objects::ObjectId chosen = fighter_formation_target(in);
    if (chosen != objects::kNoObjectId && movement_->fighter_squad(chosen)) {  // a pushed squadron (a team: dogfight)
        ft.id = chosen;
        ft.hidden = fog_object_hidden(me, ft.id, true);
    } else if (const Unit* t = live(chosen)) {
        const mv::FighterSquad* ts = t->container < teams_.containers.size() ? movement_->fighter_squad(teams_.containers[t->container].id) : nullptr;
        if (ts) {
            ft.id = ts->id;
        } else {
            ft.id = t->id;
            const tactical::Vec3 p = combat_->position(t->id);
            ft.pos = {p.x, p.y, p.z};
            const tc::CombatData& cd = combat_->data();
            const uint32_t di = combat_->desc_index(t->id);
            if (di < cd.units.size()) {
                const tc::UnitDesc& ud = cd.units[di];
                ft.radius = ud.radius;
                const int32_t hp = combat_->ordered_target(u.id) == t->id ? combat_->ordered_hardpoint(u.id) : -1;
                if (hp >= 0 && static_cast<size_t>(hp) < ud.hardpoints.size() && ud.hardpoints[static_cast<size_t>(hp)] < cd.hardpoints.size() &&
                    combat_->hardpoint_targetable(t->id, static_cast<uint32_t>(hp))) {
                    const tactical::Vec3 l = cd.hardpoints[ud.hardpoints[static_cast<size_t>(hp)]].attach_offset;
                    const tactical::Vec3 f = combat_->facing(t->id);
                    float fx = f.x, fy = f.y;
                    const float len2 = fx * fx + fy * fy;
                    if (len2 > 0.0f) {
                        const float inv = 1.0f / dmath::sqrt(len2);
                        fx = fx * inv;
                        fy = fy * inv;
                    } else {
                        fx = 1.0f;
                        fy = 0.0f;
                    }
                    ft.hard_point = hp;
                    ft.pos = {p.x + (l.x * fx - l.y * fy), p.y + (l.x * fy + l.y * fx), p.z + l.z};
                }
            }
        }
        ft.hidden = fog_object_hidden(me, ft.id, true);
    }
    movement_->set_fighter_target(addr, ft);
}

// enter_idle (§4.7 step 4, 0x5c9ca0 -> 0x406370(team, null)): the squadron's team target is dropped - every member's
// TARGETING Set_Target(null), the hard points' targets too - so the targeting service rescans on its next due frame; the
// formation and its blocks are kept (§4.7, §4.9 step 3). S7 t25 (§4.10 D): enter_idle comes from the movement tick's
// EnterIdle events, raised only at its four retail call sites (Directed_Combat NoTarget, Moving path complete); the t22
// state-transition detection (which also caught the Dead_Stop / hyperspace ends) is gone. A member's ordered target that
// stands for its order's object block (the Attack / Attack_Move object) is kept [port: the block is the ordered slot];
// Provoke / Retarget orders (team targets only in retail) are dropped.
void TacticalBattle::fighter_enter_idle() {
    if (!space_ || !movement_) return;
    std::vector<objects::ObjectId> keys;  // first-seen order (event order)
    for (const mv::FighterEvent& e : movement_->fighter_events()) {
        if (e.kind != mv::FighterEvent::EnterIdle) continue;
        const Unit* u = unit_by_id(e.who);
        if (!u) continue;
        const objects::ObjectId key = fighter_key(*u);
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
    }
    for (const objects::ObjectId key : keys) {
        std::span<const objects::ObjectId> members(&key, 1);
        if (const mv::FighterSquad* s = movement_->fighter_squad(key)) members = s->members;
        const FighterFormationRecord* r = fighter_formation(key);
        for (const objects::ObjectId m : members) {
            if (!combat_->has_unit(m) || combat_->current_target(m) == objects::kNoObjectId) continue;
            const objects::ObjectId o = combat_->ordered_target(m);
            if (o != objects::kNoObjectId && (o == combat_->attack_goal(m) || (r && o == r->goal_object))) continue;
            combat_->clear_targets(m);
        }
    }
}

objects::ObjectId TacticalBattle::fighter_combat_unit(objects::ObjectId id) const {
    for (const mv::FighterSquad& s : movement_->fighter_squads())
        if (s.id == id) return s.members.empty() ? objects::kNoObjectId : s.members.front();
    return id;
}

// The locomotor's orders (0x38d730) as combat attack orders, in event order: Provoke (§4.5 step 2.2) - squadron `who`
// attacks `target`, unless `who` has unit ability 0x29 (ION_CANNON_SHOT) or 0x22 (LUCKY_SHOT) active (0x39b950; the
// spec names them by number only); Retarget (§4.3) - container `who` attacks a dogfight-cell entry. Every live member
// of `who` (or `who` itself when it is a unit) is ordered at the target object (a squadron: its leader).
void TacticalBattle::forward_fighter_events() {
    for (const mv::FighterEvent& e : movement_->fighter_events()) {
        if (e.kind == mv::FighterEvent::EnterIdle) continue;  // fighter_enter_idle
        if (e.kind == mv::FighterEvent::Provoke && abilities_ && (abilities_->is_active(e.who, 0x29) || abilities_->is_active(e.who, 0x22)))
            continue;
        const objects::ObjectId tgt = fighter_combat_unit(e.target);
        if (tgt == objects::kNoObjectId || !combat_->has_unit(tgt) || !combat_->alive(tgt)) continue;
        auto order = [&](objects::ObjectId m) {
            if (m == tgt || !combat_->has_unit(m) || !combat_->alive(m)) return;
            if (!combat_->is_enemy(combat_->owner(m), combat_->owner(tgt))) return;
            combat_->order_attack(m, tgt);
        };
        bool squad = false;
        for (const mv::FighterSquad& s : movement_->fighter_squads())
            if (s.id == e.who) {
                squad = true;
                for (const mv::ObjectId m : s.members) order(m);
            }
        if (!squad) order(e.who);
    }
}

const TacticalBattle::PresenceTypeInfo& TacticalBattle::presence_info(uint32_t type) {
    // Presence_Induced_Animations entries ("<anim type>, <type>, <type>, ..."). [port] repeated tags reach the
    // port as one flat token list, so a token naming a ModelAnimType starts the next entry.
    if (queries_.presence_cache.size() < catalog_->types().size()) queries_.presence_cache.resize(catalog_->types().size());
    static const PresenceTypeInfo kNone{};
    if (type >= queries_.presence_cache.size()) return kNone;
    PresenceTypeInfo& info = queries_.presence_cache[type];
    if (info.parsed) return info;
    info.parsed = true;
#ifdef ALAMO_SIM_HAVE_ANIM
    const objects::GameObjectTypes& ty = catalog_->types();
    const auto t = static_cast<objects::TypeIndex>(type);
    info.range = ty.get(t, objects::tags::Presence_Range);
    for (std::string_view tok : ty.get(t, objects::tags::Presence_Induced_Animations)) {
        while (!tok.empty() && std::isspace(static_cast<unsigned char>(tok.front()))) tok.remove_prefix(1);
        while (!tok.empty() && std::isspace(static_cast<unsigned char>(tok.back()))) tok.remove_suffix(1);
        if (tok.empty()) continue;
        const int32_t a = anim::find_anim_type(tok);
        if (a >= 0) {
            info.anims.push_back({a, {}});
        } else if (!info.anims.empty()) {
            const objects::TypeIndex r = ty.resolve_name(tok);
            if (r != objects::kNone) info.anims.back().second.push_back(static_cast<uint32_t>(r));
        }
    }
#endif
    return info;
}

void TacticalBattle::imposing_presence(objects::ObjectStore& store, const std::vector<uint8_t>& gated) {
#ifdef ALAMO_SIM_HAVE_ANIM
    // s78l t03 (TACTICAL_COMBAT slot 47 "s78l t03" (c), TACTICAL_GAPS 6.2): IMPOSING_PRESENCE 0x624ab0 on its interval-30
    // schedule (the store's: first due frame drawn at the attach, TACTICAL_GAPS 6.4). Each due presence object P (alive,
    // the behaviour enabled; death clones keep it) refreshes, for every battle unit R with IDLE that the cube of half size
    // P's Presence_Range around P finds, not dying, whose type lists P's type in Presence_Induced_Animations, R's record of P
    // to int(FPS x Unit_Presence_Relaxation_Time). #365 (R3f t06 [H], parked branch ANIM_PARTICLES §A.11): the cube is a
    // Query_AABB 0x20e780 over the projectile-collidable tree GOM +0xd8 - every object whose TREE BOX overlaps it, no
    // centre re-test. Skipped for an R with a target (TARGETING, a team member: its container's; suspended or not) or that
    // the moving gate stops. No draws; the order of the writes does not change the result.
    // [port] R is a battle unit (the gates read the unit tables); the tree's other objects with IDLE get no record.
    const GameMode* gm = hooks_ ? hooks_->anim_mode() : nullptr;
    if (!anim_ || !gm || &gm->primary() != &store || !services_.tick.mode || &services_.tick.mode->primary() != &store) return;
    const float fr = static_cast<float>(anim::kSimTicksPerSecond) * cfg_.presence_relaxation_seconds;  // #365: GameConstants when set
    const int32_t frames = fr >= 1.0f ? (fr < 1.0e9f ? static_cast<int32_t>(fr) : 1000000000) : 0;  // frame-cast-ok: range-guarded above
    if (frames < 1) return;
    anim::AnimBehaviors& beh = anim_->behaviors(*gm);
    const tactical::SpatialTree& tree = services_.tick.mode->trees().all();  // GOM +0xd8
    tactical::QueryContext& ctx = queries_.presence_query;
    const uint32_t mf = store.mode_frame();
    const objects::BehaviorTypeId kImposingPresence = 0x40;
    for (const objects::ObjectHandle p : store.all_objects()) {
        if (!store.alive(p)) continue;
        const uint32_t bi = store.behavior_index(p, kImposingPresence);
        if (bi == objects::kNone || !store.behavior_enabled(p, bi) || store.behavior_next_service(p, bi) > mf) continue;
        store.set_behavior_next_service(p, bi, mf + std::max<uint32_t>(1u, store.behavior_interval(p, bi)));
        const uint32_t pt = store.type(p);
        const float range = presence_info(pt).range;
        const Vec3 pp = store.position(p);
        const objects::ObjectId pid = store.id(p);
        tactical::Aabb cube;
        cube.min = {pp.x - range, pp.y - range, pp.z - range};
        cube.max = {pp.x + range, pp.y + range, pp.z + range};
        for (const tactical::EntityHandle hit : tree.query_aabb(cube, tactical::kSkipDead, ctx)) {
            const Unit* up = unit_by_id(static_cast<objects::ObjectId>(hit));
            if (!up) continue;
            const Unit& u = *up;
            const size_t i = static_cast<size_t>(up - units_.data());
            if (!u.alive || u.retreated || !store.active(u.h) || !store.has_behavior(u.h, objects::beh::Idle)) continue;
            if (i < gated.size() && gated[i]) continue;
            if (combat_->has_unit(u.id) && combat_->current_target(u.id) != tc::kNoObject) continue;
            bool listed = false;
            for (const auto& e : presence_info(store.type(u.h)).anims)
                listed = listed || std::find(e.second.begin(), e.second.end(), pt) != e.second.end();
            if (listed) beh.presence_refresh(u.id, pid, frames);
        }
    }
#else
    (void)store, (void)gated;
#endif
}

int32_t TacticalBattle::presence_pick(const objects::ObjectStore& st, int32_t unit, const anim::IdleRecord* records, size_t count) {
#ifdef ALAMO_SIM_HAVE_ANIM
    // The default idle type's presence step (0x395920 step 2): among the records whose object still exists the largest
    // value wins; on <= an allied record (0x2823e0) replaces a non-allied best (ascending presence id); the idle = the
    // first Presence_Induced_Animations entry of the unit's type listing the winner's type, else none (the plain idle).
    const objects::ObjectHandle uh = st.find(unit);
    if (!st.exists(uh)) return anim::kNoAnimType;
    const int32_t uo = st.owner(uh);
    bool have = false, best_allied = false;
    int32_t best_frames = 0;
    objects::TypeIndex best_type = objects::kNone;
    for (const anim::IdleRecord& r : std::span<const anim::IdleRecord>(records, count)) {
        const objects::ObjectHandle ph = st.find(r.presence);
        if (!st.exists(ph)) continue;
        const int32_t po = st.owner(ph);
        // 0x2823e0: relation == 0 (self or Ally); a neutral (not an enemy) presence owner is not allied.
        const bool allied = po == uo || (galaxy_ && galaxy_->allied(po, uo));
        if (!have || r.frames > best_frames || (allied && !best_allied)) {
            have = true;
            best_frames = r.frames;
            best_allied = allied;
            best_type = st.type(ph);
        }
    }
    if (!have) return anim::kNoAnimType;
    for (const auto& e : presence_info(st.type(uh)).anims)
        if (std::find(e.second.begin(), e.second.end(), static_cast<uint32_t>(best_type)) != e.second.end()) return e.first;
    return anim::kNoAnimType;
#else
    (void)st, (void)unit, (void)records, (void)count;
    return -1;
#endif
}

void TacticalBattle::set_animation(SimAnimation* anim) {
    anim_ = anim;
#ifdef ALAMO_SIM_HAVE_ANIM
    // mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §B4 "Blend times"): the GameConstants locomotor blends; the idle behaviour's
    // global (idle_blend_seconds) stays the service's own.
    if (!anim_ || !catalog_) return;
    const BattleCatalog::LocomotorBlends& b = catalog_->locomotor_blends();
    anim::AnimTunables t = anim_->tunables();
    t.move_blend_seconds = b.move;
    t.idle_walk_blend_seconds = b.idle_walk;
    t.crouch_idle_walk_blend_seconds = b.crouch_idle_walk;
    t.team_move_blend_seconds = b.team_move;
    t.team_crouch_move_blend_seconds = b.team_crouch_move;
    t.infantry_turn_blend_seconds = b.infantry_turn;
    anim_->set_tunables(t);
#endif
}

void TacticalBattle::play_turn_clip_events(SimRng& rng, uint64_t gframe) {
    std::vector<mv::MovementSystem::TurnClipEvent> ev = movement_->take_turn_clip_events();
#ifdef ALAMO_SIM_HAVE_ANIM
    // s78l t02 (MOVEMENT §3.5.1 "Arrival turn, details"), in the movement's order (ascending id): a clip event plays
    // `anim` with index 0xFFFF (synced variant draw only when the clip has >= 2 variants), loop 0, at ev.speed, blend
    // ev.blend when >= 0 (the locomotor caps it with GC InfantryTurnBlendTime 0x140b16d28), else the clip's global ([port] the move blend tunable: the
    // globals 0x140b398fc / 0x140b39900 are unread); an idle event plays the default idle type (slot 47: index 0,
    // Loop_Idle_Anim_00, [port] the idle blend for 0x140b39908, speed 1) unless the unit burns.
    anim::AnimWorld* w = hooks_ ? hooks_->world() : nullptr;
    const GameMode* gm = hooks_ ? hooks_->anim_mode() : nullptr;
    if (!anim_ || !w || !gm) return;

    const objects::ObjectStore& st = gm->primary();
    const anim::PresenceIdleFn presence = [this, &st](anim::ObjectId unit, std::span<const anim::IdleRecord> recs) {
        return presence_pick(st, unit, recs.data(), recs.size());
    };
    for (const mv::MovementSystem::TurnClipEvent& e : ev) {
        if (!w->contains(e.id)) continue;
        if (e.idle) {
            if (combat_->has_unit(e.id) && combat_->burning(e.id)) continue;
            if (anim_->play_default_idle(*gm, e.id, gframe, &presence)) ++stats_.anim_plays;
            continue;
        }
        if (e.anim < 0) continue;
        anim::PlayRequest r;
        r.type = e.anim;
        r.index = anim::kRandomVariant;
        r.loop = false;
        r.speed = e.speed;
        r.blend_seconds = e.blend >= 0.0f ? e.blend : w->tunables().move_blend_seconds;
        const anim::AnimModel* m = w->model(e.id);
        if (m && m->variant_count(e.anim) < 2) r.index = 0;  // one variant: no draw (0x1ffb40 returns at once)
        if (w->play(e.id, r, &rng, gframe) == anim::PlayResult::Played) ++stats_.anim_plays;
    }
#else
    (void)rng, (void)gframe;
#endif
}

anim::AnimWorld* TacticalBattle::anim_world_now() const {
#ifdef ALAMO_SIM_HAVE_ANIM
    return hooks_ ? hooks_->world() : nullptr;
#else
    return nullptr;
#endif
}

int32_t TacticalBattle::world_clip_type(objects::ObjectId id) const {
#ifdef ALAMO_SIM_HAVE_ANIM
    const anim::AnimWorld* w = anim_world_now();
    if (w && w->contains(static_cast<anim::ObjectId>(id))) return w->current_type(static_cast<anim::ObjectId>(id));
#else
    (void)id;
#endif
    return -1;
}

const GameMode* TacticalBattle::anim_mode_now() const {
#ifdef ALAMO_SIM_HAVE_ANIM
    return hooks_ ? hooks_->anim_mode() : nullptr;
#else
    return nullptr;
#endif
}

bool TacticalBattle::anim_engaged_clip(objects::ObjectId id) const {
    // cu8g t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.3): HOLSTER_WEAPON's "engaged" clip test - the current animation type is ATTACK
    // (5) or SPINMOVE (0x68). Without the animation service: false.
#ifdef ALAMO_SIM_HAVE_ANIM
    const anim::AnimWorld* w = hooks_ ? hooks_->world() : nullptr;
    if (!w || !w->contains(id)) return false;
    const int32_t t = w->current_type(id);
    return t == static_cast<int32_t>(anim::kAnimAttack) || t == static_cast<int32_t>(anim::kAnimSpinMove);
#else
    (void)id;
    return false;
#endif
}

void TacticalBattle::drive_animation(objects::ObjectStore& store, SimRng& rng, uint64_t gframe) {
#ifdef ALAMO_SIM_HAVE_ANIM
    // R3 anim: WalkLocomotor (0x61f840, A.7 walk / move / turn rows) and the idle behaviour (0x62e570) for battle
    // units, through SimAnimation::service_locomotor (rules in anim_behaviors.hpp); Berserker state first.
    oi_ability_anims(gframe);  // ability clips made between ticks (Lua, commands after the last tick)
    anim::AnimWorld* w = hooks_ ? hooks_->world() : nullptr;
    const GameMode* gm = hooks_ ? hooks_->anim_mode() : nullptr;
    if (!anim_ || !w || !gm) return;
    const objects::ObjectStore& st = gm->primary();
    const bool land = gm->kind() == objects::ModeKind::Land;
    // s78l t03 (a) (TACTICAL_COMBAT slot 47 "s78l t03"): the IDLE moving gate = the locomotor's vf +0x110. Walk / Bike /
    // Fighter / SimpleSpace: a path on the stack, whatever the speed ([port] has_goal, a pushed walk, or the Walk arrival
    // turn - UnitView::arrival_turn - which retail runs with the path still stacked: MOVEMENT 3.5.1); JetPack: state != Walk Stopped; Flying / LandBomber: [port] the goal (formation tests not
    // modelled); a land team member on the Default locomotor (LandTeamInfantry): its container's, [port] the container
    // follows its first live member, so that member's. No locomotor (not movable): never gated.
    const auto own_moving = [&](const Unit&, const mv::UnitView& v) {
        if (v.locomotor == mv::LocomotorKind::Jetpack) return v.loco_state != mv::LocoState::WalkStopped;
        return v.has_goal || v.pushed || v.arrival_turn;  // the arrival turn keeps the path stacked
    };
    const auto team_of = [&](const Unit& u) -> uint32_t {
        return land && u.container < teams_.containers.size() && teams_.containers[u.container].team && !teams_.containers[u.container].removed
                   ? u.container
                   : 0xFFFFFFFFu;
    };
    // s78n t26.1 review (MOVEMENT §3.2.1 item 3): a walk that ended deployed this tick (0x16 -> 0x19) sets the Deploy clip on
    // its last frame (blend 0.2, rate 1.0; [port] variant 0, no draw), whatever clip plays (Deployed_Walk, a turn, an idle)
    for (const objects::ObjectId id : movement_->deploy_pose_events())
        if (const Unit* du = unit_by_id(id); du && du->alive && !du->retreated && w->contains(id) && anim_->deploy_at_end(*gm, id, gframe))
            ++stats_.anim_plays;
    std::vector<int8_t> head_moving(teams_.containers.size(), -1);  // per team container: its first live member's gate
    queries_.idle_gate.assign(units_.size(), 0);
    for (size_t i = 0; i < units_.size(); ++i) {
        const Unit& u = units_[i];
        if (!u.alive || u.retreated || !u.movable || !movement_->has_unit(u.id)) continue;
        const mv::UnitView v = movement_->view(u.id);
        const bool own = own_moving(u, v);
        const uint32_t c = team_of(u);
        if (c != 0xFFFFFFFFu && head_moving[c] < 0) head_moving[c] = own ? 1 : 0;
        const bool moving = (c != 0xFFFFFFFFu && v.locomotor == mv::LocomotorKind::Default) ? head_moving[c] > 0 : own;
        // Allow_Idle_When_Moving (+0x85) exempts the unit from the gate (the IDLE service and the presence writer alike).
        queries_.idle_gate[i] = static_cast<uint8_t>(moving && !anim_->params_for(store.type(u.h), gm->kind()).allow_idle_when_moving);
    }
    imposing_presence(store, queries_.idle_gate);
    // r3h t05 (L1_S4 §3.6, UC init 0x5d70f0): an under-construction object plays Build (0x4a), index 0, one-shot, blend 0,
    // at speed (clip length in seconds) / Tactical_Build_Time_Seconds, from its creation. [port] Its row exists from the
    // sync after the spawn, so the clip starts one frame late at the position one frame of advance gives.
    for (const PadState& ps : pads_.all()) {
        if (ps.uc == objects::kNoObjectId || !w->contains(ps.uc)) continue;
        const objects::ObjectHandle uh = st.find(ps.uc);
        if (!st.alive(uh)) continue;
        const int32_t secs = std::max(0, catalog_->types().get(st.type(uh), objects::tags::Tactical_Build_Time_Seconds));
        const uint32_t start = ps.uc_end - static_cast<uint32_t>(secs) * 30u;
        if (frame_ != start + 1u) continue;
        const anim::AnimModel* m = w->model(ps.uc);
        const anim::ClipRef* c = m ? m->clip(74, 0) : nullptr;
        if (!c || !c->clip || !(c->clip->fps > 0.0f)) continue;
        anim::PlayRequest r;
        r.type = 74;  // Build
        r.speed = secs > 0 ? (static_cast<float>(c->clip->frame_count) / c->clip->fps) / static_cast<float>(secs) : 1.0f;
        r.start_frame = c->clip->fps / static_cast<float>(anim::kSimTicksPerSecond) * r.speed;
        if (w->play(ps.uc, r, nullptr, gframe) == anim::PlayResult::Played) ++stats_.anim_plays;
    }
    bt_skirmish_pad_sell(st);  // a skirmish start without pre-build plays Pad_Sell on the pre-placed pads
    // The default idle type's presence step (0x395920 step 2): among the records whose object still exists the largest
    // value wins; on <= an allied record (0x2823e0) replaces a non-allied best (ascending presence id); the idle = the
    // first Presence_Induced_Animations entry of the unit's type listing the winner's type, else none (the plain idle).
    const anim::PresenceIdleFn presence = [this, &st](anim::ObjectId unit, std::span<const anim::IdleRecord> recs) {
        return presence_pick(st, unit, recs.data(), recs.size());
    };
    for (size_t i = 0; i < units_.size(); ++i) {
        const Unit& u = units_[i];
        if (!u.alive || u.retreated || !w->contains(u.id)) continue;
        const bool berserk = abilities_->is_active(u.id, ta::kBerserker);
        anim_->set_berserker(*gm, u.id, berserk);
        // r3h t04 (§4.14 "What else ends them"): the ability record follows the world's primary clip (a Lua / cinematic
        // play, a flinch or a refused play replaced the ability's clip: Generic / Arc / Eat abort at their next update).
        abilities_->observe_clip(u.id, w->current_type(u.id), frame_);
        // r3h t03 [port]: while the Berserker runs, its SpinMove (the ability's plays) owns the primary slot: no locomotor
        // clip and no IDLE service (retail's redirect would end the ability on a locomotor clip, §4.15). r3h t01 (§4.14
        // "Hold"): the same while an ability clip of the record runs (the hold suspends IDLE and stops the locomotor).
        if (berserk || abilities_->ability_clip_running(u.id, frame_)) continue;
        // s78k t02 (TACTICAL_COMBAT slot 47 "s78k t02", IdleBehavior 0x62e570) [H]: the IDLE service reads the TARGETING
        // behaviour's target (a land team member: its head's) whether or not it is suspended (Prevent_All_Fire), and
        // draws Get_Int(0, FPS) every service while one is held. current_target keeps the target while suspended.
        const anim::IdleTarget target = !combat_->has_unit(u.id)                         ? anim::IdleTarget::None
                                        : combat_->current_target(u.id) != tc::kNoObject ? anim::IdleTarget::Target
                                                                                         : anim::IdleTarget::NoTarget;
        const bool gated = queries_.idle_gate[i] != 0;
        anim::LocomotorInput in;
        in.movable = u.movable;
        in.on_path = gated;
        in.target = target;
        // r3g t06 (TACTICAL_GAPS §6.2, 0x395920 step 1): SPREAD_OUT on the unit (member flag obj +0x448) makes it crouched:
        // default idle 71 Idle Crouch, CROUCHMOVE / crouch turns; the idle service restarts on the crouch-class change (#363).
        in.crouched = abilities_ && abilities_->spread_out(u.id);
        // r3h t05 (ANIM_PARTICLES §A.7 move row, object +0x3a1 & 2): a burning unit moves with FIRE_MOVE (61).
        in.burning = combat_->has_unit(u.id) && combat_->burning(u.id);
        if (u.movable) {
            const mv::UnitView v = movement_->view(u.id);
            // s78n t26.1 review: only 0x19 with the walking-deployed flag leaves the deploy states to the locomotor clips
            // (clip 115); 0x18 with the flag set (an order shorter than M while deploying) keeps its Deploy clip.
            if (v.deploy_state != mv::LocoState::None && !(v.deploy_state == mv::LocoState::WalkDeployed && v.walk_deployed)) {
                // S8 t11 follow-up (MOVEMENT §3.2, 0x61e930): the Walk deploy states own the animation - the Deploy /
                // Undeploy clip (synced random variant at Deployment_Anim_Rate) starts when the locomotor starts timing
                // it; Deployed keeps the finished clip. [port] a reversed clip is drawn from its first frame.
                // the IDLE deploy gate (deploying / undeploying / deployed) returns with nothing changed.
                // the deployed pose after a deployed walk is set above (deploy_pose_events).
                if (v.deploy_state != mv::LocoState::WalkDeployed && v.deploy_clip >= 0 && w->current_type(u.id) != v.deploy_clip &&
                    anim_->deploy(*gm, u.id, v.deploy_clip == static_cast<int32_t>(anim::kAnimUndeploy), rng, gframe))
                    ++stats_.anim_plays;
                continue;
            }
            // s78n t26.1 (MOVEMENT §3.2.1 item 3, state 0x13 0x61f840): walking deployed plays clip 115 (Deployed_Walk) at
            // Deployed_Walk_Anim_Speed x the speed over the UNDEPLOYED effective max (the move step's f, §3.5.2 C.1)
            in.deployed = v.walk_deployed;
            if (v.locomotor != mv::LocomotorKind::Default) {  // REMAINING_GAPS §4.3-4.7: the locomotor picks the clip
                if (v.anim != mv::kAnimNone && w->current_type(u.id) != v.anim) {
                    anim::PlayRequest req;
                    req.type = v.anim;  // variant 0, no draw; one-shot [port: the locomotor re-requests looping states]
                    if (w->play(u.id, req, nullptr, gframe) == anim::PlayResult::Played) ++stats_.anim_plays;
                }
                // s78l t03 (a): then the IDLE service under the same moving gate as every other locomotor.
                if (anim_->service_idle(*gm, u.id, gated, target, rng, gframe, &presence)) ++stats_.anim_plays;
                continue;
            }
            in.speed = v.speed;
            in.max_speed = v.max_speed;
            in.yaw_deg = v.yaw;
            // a land team member on the Default locomotor is a LandTeamInfantry member (team clip blends). [port M]
            // the turn error / rate stay unknown here (turn_rate_deg 0): its turn clip blends InfantryTurnBlendTime.
            in.team_member = team_of(u) != 0xFFFFFFFFu;
            // the arrival turn plays its own clips (play_turn_clip_events), also on the frame it ends. The IDLE gate
            // does not count that frame as moving: the path pops inside the locomotor (behaviour 1) before the IDLE service
            // (behaviour 7) of the same frame (MOVEMENT 3.5.1 step 6).
            in.host_turn = v.arrival_turn || v.arrival_turn_ended;
            // bkx1 t04 (MOVEMENT §3.2 states 0x12 / 0x14): the walk's Walk_Transition clip, its start position and rate
            in.wt_clip = v.wt_clip;
            in.wt_pos = v.wt_pos;
            in.wt_rate = v.wt_rate;
        }
        // mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §S): the WALKMOVE cutoff is GameConstants WalkAnimationCutoff (0x140b16d04)
        stats_.anim_plays += anim_->service_locomotor(*gm, u.id, in, catalog_->walk_animation_cutoff(), cfg_.min_move_anim_ratio, rng,
                                                      gframe, &presence);
    }
#else
    (void)store, (void)rng, (void)gframe;
#endif
}

objects::ObjectHandle TacticalBattle::spawn_particle(TacticalMode& mode, int32_t type, Vec3 pos, int32_t owner) {
    // R4 B.1 layer 1: a PARTICLE GameObject (consumes an id), removed at frame + Particle_Lifetime_Frames.
    if (type < 0 || static_cast<size_t>(type) >= catalog_->types().size()) return {};
    objects::SpawnParams sp;
    sp.type = static_cast<objects::TypeIndex>(type);
    sp.owner = owner;
    sp.position = pos;
    sp.facing = {1.0f, 0.0f, 0.0f};
    const objects::ObjectHandle h = mode.primary().create(sp);  // not in the spatial trees (never a target)
    int32_t life = catalog_->types().get(sp.type, objects::tags::Particle_Lifetime_Frames);
    if (life <= 0) life = static_cast<int32_t>(cfg_.particle_default_lifetime);
    visuals_.particles.push_back({mode.primary().id(h), h, frame_ + static_cast<uint32_t>(life)});
    ++stats_.particles;
    explosion_flinch(mode, h);
    return h;
}

void TacticalBattle::place_hit_particle(objects::ObjectStore& store, objects::ObjectHandle ph, objects::ObjectHandle victim, Vec3 at,
                                        const Vec3* normal) {
    // #733 (Apply_Direct_Damage 0x4c73d0 [H], hit_particle_pose.hpp): an absorbed hit's particles are spawned turned to the
    // hit normal (0x29f810 with the 0x20acd0 angles, pitch + 90); a type with Particle_Attach_To_Collision (+0xb7) is then
    // attached to the victim (0x38d320 with inverse(bone) x the spawn transform), turned or not.
    if (!store.alive(ph)) return;
    HitParticle r;
    r.id = store.id(ph);
    r.h = ph;
    Vec3 facing{};
    float pitch = 0.0f;
    if (normal && normal_pose(*normal, facing, pitch)) {
        store.set_facing(ph, facing);
        r.normal = *normal;
    }
    // ledger: consumes GameObjectType.Particle_Attach_To_Collision
    if (store.alive(victim) && catalog_->types().get(store.type(ph), objects::tags::Particle_Attach_To_Collision)) {
        const ObjectFrame fr = object_frame(store.facing(victim));
        const Vec3 vp = store.position(victim);
        r.host = store.id(victim);
        r.offset = to_frame(fr, Vec3{at.x - vp.x, at.y - vp.y, at.z - vp.z});
        r.facing = to_frame(fr, store.facing(ph));
        r.normal_local = to_frame(fr, r.normal);
    }
    if (r.host == objects::kNoObjectId && r.normal.x == 0.0f && r.normal.y == 0.0f && r.normal.z == 0.0f) return;
    visuals_.hit_particles.push_back(r);
}

void TacticalBattle::follow_hit_particles(objects::ObjectStore& store) {
    // #733: drop the records whose particle left; move and turn the attached ones with their victim's frame. A victim that
    // left frees its particles where they are [port: retail's detach on the parent's removal was not read].
    size_t w = 0;
    for (size_t i = 0; i < visuals_.hit_particles.size(); ++i) {
        HitParticle r = visuals_.hit_particles[i];
        if (!store.alive(r.h)) continue;
        if (r.host != objects::kNoObjectId) {
            const objects::ObjectHandle vh = store.find(r.host);
            if (!store.alive(vh)) {
                r.host = objects::kNoObjectId;
            } else {
                const ObjectFrame fr = object_frame(store.facing(vh));
                const Vec3 vp = store.position(vh);
                const Vec3 d = from_frame(fr, r.offset);
                store.set_position(r.h, Vec3{vp.x + d.x, vp.y + d.y, vp.z + d.z});
                Vec3 facing = from_frame(fr, r.facing);
                float pitch = 0.0f;
                if (r.normal.x != 0.0f || r.normal.y != 0.0f || r.normal.z != 0.0f) {
                    r.normal = from_frame(fr, r.normal_local);
                    normal_pose(r.normal, facing, pitch);
                }
                store.set_facing(r.h, facing);
            }
        }
        if (r.host == objects::kNoObjectId && r.normal.x == 0.0f && r.normal.y == 0.0f && r.normal.z == 0.0f) continue;
        visuals_.hit_particles[w++] = r;
    }
    visuals_.hit_particles.resize(w);
}

bool TacticalBattle::hit_particle_pitch(objects::ObjectId id, float& pitch_rad) const {
    // #733: a turned hit particle's render pitch (normal_pose); the records are in ascending id
    const auto it = std::lower_bound(visuals_.hit_particles.begin(), visuals_.hit_particles.end(), id,
                                     [](const HitParticle& r, objects::ObjectId v) { return r.id < v; });
    if (it == visuals_.hit_particles.end() || it->id != id) return false;
    Vec3 facing{};
    return normal_pose(it->normal, facing, pitch_rad);
}

void TacticalBattle::explosion_flinch(TacticalMode& mode, objects::ObjectHandle h) {
#ifdef ALAMO_SIM_HAVE_ANIM
    // #362 (legacy ANIM_PARTICLES §A.12 [M caller]; TACTICAL_COMBAT slot 47 "s78l t03" step-2 "Start" [M] for the weight):
    // ExplosionBehavior's Initialise (vf9 0x622440) runs the area flinch 0x62e040 when an EXPLOSION object is created:
    // every object whose tree box overlaps the cube of half-extent Induced_Flinch_Range (+0x20e0, default 100) around it
    // in the projectile-collidable tree (GOM +0xd8, Query_AABB 0x20e780), with no owner, dying or self filter, gets the
    // flinch start 0x62dde0 with weight clamp(I x (1 - d^2 / (2 R^2)), 0.25, 1) - d horizontal, I = the explosion type's
    // Induced_Flinch_Intensity (+0x20e4, default 1) - and the direction victim - explosion. The flinch gates (IDLE, the
    // cooldown, the current clip) are on_hit's. [port] Victims in ascending id (the query's order; retail walks the
    // tree's list): each accepted flinch play draws the synced variant. [port] A projectile whose detonation particle is
    // an EXPLOSION flinches its victim here first (the particle precedes anim_hit), so the direct hit's own flinch finds
    // it in progress; the retail order inside Apply_Direct_Damage 0x4c73d0 was not read. [port] The anim hook's frame is
    // the tick's (TacticalAnimHooks::set_tick); a retreat self-destruct explosion (before set_tick) stamps the last one.
    objects::ObjectStore& store = mode.primary();
    if (!hooks_ || !hooks_->anim_active() || &hooks_->anim_mode()->primary() != &store || !store.exists(h) ||
        !store.has_behavior(h, objects::beh::Explosion))
        return;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = store.type(h);
    const float range = types.get(t, objects::tags::Induced_Flinch_Range);
    const float intensity = types.get(t, objects::tags::Induced_Flinch_Intensity);
    if (!(range > 0.0f)) return;  // [port] no cube (and no division by zero)
    const Vec3 at = store.position(h);
    tactical::Aabb cube;
    cube.min = {at.x - range, at.y - range, at.z - range};
    cube.max = {at.x + range, at.y + range, at.z + range};
    for (const tactical::EntityHandle hit : mode.trees().all().query_aabb(cube, tactical::QueryFilter{}, queries_.explosion_query)) {
        const objects::ObjectId id = static_cast<objects::ObjectId>(hit);
        const objects::ObjectHandle vh = store.find(id);
        if (!store.exists(vh)) continue;
        const Vec3 vp = store.position(vh);
        const Vec3 d{vp.x - at.x, vp.y - at.y, vp.z - at.z};
        hooks_->anim_flinch(id, store.facing(vh), d, anim::explosion_flinch_weight(intensity, range, anim::Float3{d.x, d.y, d.z}));
    }
#else
    (void)mode, (void)h;
#endif
}

objects::ObjectHandle TacticalBattle::spawn_death_clone(TacticalMode& mode, int32_t type, Vec3 pos, Vec3 facing, int32_t owner) {
    if (type < 0 || static_cast<size_t>(type) >= catalog_->types().size()) return {};
    objects::SpawnParams sp;
    sp.type = static_cast<objects::TypeIndex>(type);
    // storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §3.2 steps 2, 6 [H]): the clone belongs to the neutral player and starts at
    // the dying object's health, which Die has set to 0.
    const int32_t neutral = galaxy_ ? galaxy_->neutral_player() : -1;
    sp.owner = neutral >= 0 ? neutral : owner;
    sp.position = pos;
    sp.facing = facing;
    const objects::ObjectHandle h = mode.spawn_death_clone(sp);
    if (h) mode.primary().set_health(h, 0.0f);
    return h;
}

void TacticalBattle::spawn_death_explosion(TacticalMode& mode, std::span<const int32_t> list, uint32_t object_type, Vec3 pos,
                                           int32_t clone_owner, SimRng& rng) {
    // #358 (DeathBehavior's effects 0x58cf90, phases 0 and 2 [H], read in the decompile): one entry of the list picked with
    // the synced 0x1ffb40(0, n - 1) - which returns without a draw for n = 1 - spawned at 0x398440(object) = the object's
    // position + (0, 0, its type's Ranged_Target_Z_Adjust +0x4dc). [port, tier 3] Entries that resolve to no type are dropped
    // before the draw (#221; only a list naming missing types draws differently). storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §3.4 [H]): owned by the clone's owner (the
    // neutral player); an Is_Decoration explosion type goes to the mode's secondary store, which the port marks
    // objects::kFlagMapDecoration (kept in the primary store for drawing, out of the CRC, the trace and the Lua searches).
    const objects::GameObjectTypes& types = catalog_->types();
    std::vector<int32_t> valid;
    for (const int32_t t : list)
        if (t >= 0 && static_cast<size_t>(t) < types.size()) valid.push_back(t);
    if (valid.empty()) return;
    size_t pick = 0;
    if (valid.size() > 1) pick = static_cast<size_t>(rng.range_int(0, static_cast<int32_t>(valid.size()) - 1));
    const int32_t type = valid[pick];
    if (object_type < types.size())
        pos.z += types.get(static_cast<objects::TypeIndex>(object_type), objects::tags::Ranged_Target_Z_Adjust);  // ledger: consumes GameObjectType.Ranged_Target_Z_Adjust
    const size_t before = visuals_.particles.size();
    spawn_particle(mode, type, pos, clone_owner);
    if (visuals_.particles.size() == before) return;
    if (types.get(static_cast<objects::TypeIndex>(type), objects::tags::Is_Decoration))
        mode.primary().set_flag(visuals_.particles.back().h, objects::kFlagMapDecoration);
}

void TacticalBattle::spawn_death_explosion_start(TacticalMode& mode, uint32_t holder_type, Vec3 pos, int32_t owner, SimRng& rng, bool spin) {
    // 0x58cf90 phase 0 (Death_Explosions, +0xcd8) of the DeathBehavior holder `holder_type` at `pos` - or, for a spin-away,
    // phase 1 (Spin_Away_On_Death_Explosion, +0x2210 [H]) - the pick and lift of spawn_death_explosion, owned by the neutral
    // player (the clone's owner, storyb t17 §3.4 [H]; `owner` without one). #357: a spin-away's phase 0 runs at its end
    // (service_spin_wrecks).
    const std::vector<int32_t> list =
        resolved_type_list(holder_type, spin ? objects::tags::Spin_Away_On_Death_Explosion : objects::tags::Death_Explosions);
    if (list.empty()) return;
    const int32_t neutral = galaxy_ ? galaxy_->neutral_player() : -1;
    spawn_death_explosion(mode, list, holder_type, pos, neutral >= 0 ? neutral : owner, rng);
}

std::vector<int32_t> TacticalBattle::resolved_type_list(uint32_t type, const objects::ListTag& tag) const {
    const objects::GameObjectTypes& types = catalog_->types();
    std::vector<int32_t> out;
    if (type >= types.size()) return out;
    for (const std::string_view n : types.get(static_cast<objects::TypeIndex>(type), tag)) {
        const std::string_view name = ascii_trim(n);
        const objects::TypeIndex t = name.empty() ? objects::kNone : types.resolve_name(name);
        if (t != objects::kNone && t < types.size()) out.push_back(static_cast<int32_t>(t));
    }
    return out;
}

void TacticalBattle::spawn_death_explosion_end(TacticalMode& mode, objects::ObjectHandle clone, SimRng& rng) {
    // #221: DeathBehavior's effects 0x58cf90 phase 2, whose only caller is the behaviour-detach hook 0x58d830 (vtable slot
    // 15) that the object destructor runs for every behaviour (0x38a310 -> 0x3893e0 -> 0x3a52f0; traced in PR #218 [M]):
    // every deletion of a death clone spawns one entry of the clone type's Death_Explosions_End (+0xcf8; data +0xd00,
    // count +0xd08) - the pick and lift of spawn_death_explosion (#358) - at the clone's position plus the clone type's
    // (x, y) half extents 0x371be0 turned by the clone's facing yaw, owned by the clone's owner. [port, presentation: no sim
    // reader] No Layer_Z_Adjust lift, particle facing, projectile pack or camera shake 0x2cdbb0. Not called at the battle's end (remove_death_clones without an RNG): see there. A remove-at-once
    // clone's entry comes after the dying unit's phase-0 Death_Explosions object (its callers spawn that first), as
    // retail's phase 0 runs before the deletion.
    const objects::ObjectStore& store = mode.primary();
    if (!store.exists(clone)) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const auto ct = static_cast<uint32_t>(store.type(clone));
    if (ct >= types.size()) return;
    const std::vector<int32_t> list = resolved_type_list(ct, objects::tags::Death_Explosions_End);
    if (list.empty()) return;
    float hx = 0.0f, hy = 0.0f;
    type_half_extents(ct, hx, hy);
    float s = 0.0f, c = 1.0f;
    dmath::sincos(yaw_of(store.facing(clone)) * (dmath::kPiF / 180.0f), s, c);
    Vec3 at = store.position(clone);
    at.x += hx * c - hy * s;
    at.y += hx * s + hy * c;
    spawn_death_explosion(mode, list, ct, at, store.owner(clone), rng);
}

bool TacticalBattle::death_clone_corpse_path(uint32_t dying_type, int32_t clone_type, int32_t key) const {
    // legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.6 [L]: the clone is made by the mode's other object manager (mode +0x20, the
    // secondary / local store of OBJECT_RUNTIME §1 [M]) when the dying type is in category Infantry, the clone type has
    // none of HIDE_WHEN_FOGGED (0x19), IMPOSING_PRESENCE (0x40), LAND_OBSTACLE (0x14), PROXIMITY_MINE (0x55) and the
    // key is not 4 (Force lightning). [port] The 0x5051d0 test is not read (taken as passing). A secondary-store object
    // takes no sim id, so the port makes no object at all: the clone lives only as the dying unit's corpse row
    // (SimAnimation::corpse_clone). Vanilla: the typed infantry clones (Infantry_*_Death_Clone_*: melt, disruptor) take
    // it; the own-type infantry clones keep the primary path (their types have HIDE_WHEN_FOGGED).
    const objects::GameObjectTypes& types = catalog_->types();
    if (clone_type < 0 || static_cast<size_t>(clone_type) >= types.size() || dying_type >= types.size() || key == 4) return false;
    if (!queries_.infantry_category) {
        const auto m = types.enums().get(objects::EnumId::GameObjectCategory).lookup("Infantry");
        queries_.infantry_category = m ? static_cast<uint64_t>(*m) : ~uint64_t{0};
    }
    if (*queries_.infantry_category == ~uint64_t{0} || (types.get(dying_type, objects::tags::CategoryMask) & *queries_.infantry_category) == 0) return false;
    const auto ct = static_cast<objects::TypeIndex>(clone_type);
    // storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §3.2 step 4 [H]): the clone type's generic <Behavior> set only (not the
    // Land / Space / Galactic sets), and 0x5051d0: a collision-avoiding (Avoidance_Disabled false, a UnitCollisionClass)
    // death-clone obstacle (IsDeathCloneObstacle) keeps the primary path.
    for (const objects::BehaviorTypeId b : {objects::BehaviorTypeId{0x19}, objects::BehaviorTypeId{0x40}, objects::BehaviorTypeId{0x14},
                                            objects::BehaviorTypeId{0x55}})
        if (types.has_behavior(ct, objects::BehaviorSet::Generic, b)) return false;
    if (!types.get(ct, objects::tags::Avoidance_Disabled) && !types.get_string(ct, objects::tags::UnitCollisionClass).empty() &&
        types.get(ct, objects::tags::IsDeathCloneObstacle))
        return false;
    return true;
}

objects::ObjectHandle TacticalBattle::spawn_prop(TacticalMode& mode, int32_t type, Vec3 pos, Vec3 facing, int32_t owner) {
    if (type < 0 || static_cast<size_t>(type) >= catalog_->types().size()) return {};
    objects::SpawnParams sp;
    sp.type = static_cast<objects::TypeIndex>(type);
    sp.owner = owner;
    sp.position = pos;
    sp.facing = facing;
    return mode.spawn(sp, 1.0f);
}

void TacticalBattle::consume_events(TacticalMode& mode, SimRng& rng) {
    objects::ObjectStore& store = mode.primary();
    // #360 / #382 / #402: events_.consumed is kUnread from the combat tick (abilities_combat); each step below marks its list read
    // a. damage events -> DAMAGE_TRACKING (call order, before the deaths disable the victims).
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    // A1_READINGS §7 [H; M flag names]: amount = the actual hull + shield loss (shield absorbed + hull damage; a hit
    // routed to a hard point changes neither), recorded only when > 0 and only for DAMAGE_TRACKING victims. A per-attacker
    // entry needs the source type's Is_Valid_Target (+0x6b) and Collidable_By_Projectile_Living (+0x41); its key is the
    // source's TEAM parent when it has one. §30.2 [H]: the hull part is the clamped loss (hullBefore - max(0, hullAfter),
    // 0 when the cannot-die restore ran), so the killing hit records at most the remaining hull. [port] The running total /
    // last-damage frame (+0x8 / +0x50) are not kept (nothing reads them yet).
    {
        const objects::GameObjectTypes& dtypes = catalog_->types();
        for (const tc::DamageEvent& e : combat_->damage_events()) {
            if (e.source == tc::kNoObject || !damage_tracking_.tracks(static_cast<int32_t>(e.victim))) continue;
            const float amount = e.absorbed + (e.hardpoint < 0 ? e.hull_lost : 0.0f);
            if (!(amount > 0.0f)) continue;
            const objects::ObjectHandle sh = store.find(static_cast<objects::ObjectId>(e.source));
            if (!store.alive(sh)) continue;
            const objects::TypeIndex st = store.type(sh);
            if (st >= dtypes.size() || !dtypes.get(st, objects::tags::Is_Valid_Target) || !dtypes.get(st, objects::tags::Collidable_By_Projectile_Living))
                continue;
            auto key = static_cast<int32_t>(e.source);
            if (const Unit* su = unit_by_id(static_cast<objects::ObjectId>(e.source)); su && su->container != 0xFFFFFFFFu &&
                                                                                       teams_.containers[su->container].team)
                key = static_cast<int32_t>(teams_.containers[su->container].id);
            damage_tracking_.record(static_cast<int32_t>(e.victim), key, amount);
        }
    }
#endif
    // b. projectile detonations -> PARTICLE objects: detonation particle, then the synced hit pick.
    for (const tc::HitEvent& e : combat_->hit_events()) {
        if (e.projectile_desc >= tables_state_.data->projectiles.size()) continue;
        const BattleTables::ProjectileVisuals& pv = tables_state_.data->projectiles[e.projectile_desc];
        const Vec3 at = sv(e.position);
        if (e.victim == tc::kNoObject) {  // tru1 t08 (TRU1_A_RE_ANSWERS B1 / B2): ground hit or expiry, no fallback
            spawn_particle(mode, e.ground ? pv.ground : pv.lifetime, at, e.owner);
            continue;
        }
        const int32_t det = e.absorbed ? pv.absorbed : (e.armor_reduced && pv.armor_reduced >= 0 ? pv.armor_reduced : pv.detonation);
        // #733 (0x4c73d0 [H]): an absorbed hit's particles face the hit normal, minus the projectile's LastKnownVelocity
        // [port: no struck-mesh normal]; Particle_Attach_To_Collision types stick to the victim (place_hit_particle).
        const objects::ObjectHandle vh = store.find(e.victim);
        const Vec3 normal{-e.travel.x, -e.travel.y, -e.travel.z};
        const Vec3* turn = e.absorbed ? &normal : nullptr;
        place_hit_particle(store, spawn_particle(mode, det, at, e.owner), vh, at, turn);
#ifdef ALAMO_SIM_HAVE_ANIM
        hooks_->anim_hit(e, pv.flinch_intensity);  // R3 anim: flinch
#endif
        if (e.pick < 0 || !store.exists(vh)) continue;
        if (const BattleTables::UnitVisuals* vis = visuals_of_type(static_cast<uint32_t>(store.type(vh)))) {
            const std::vector<int32_t>& list = e.absorbed ? vis->shield_hit : vis->hit;
            if (static_cast<size_t>(e.pick) < list.size())
                place_hit_particle(store, spawn_particle(mode, list[static_cast<size_t>(e.pick)], at, store.owner(vh)), vh, at, turn);
        }
    }
    // c. hardpoint destructions: Death_Explosion_Particles, then Death_Breakoff_Prop (each an id).
    for (const tc::HardpointEvent& e : combat_->hardpoint_events()) consume_hardpoint_event(mode, e);
    events_.consumed.hardpoints = static_cast<uint32_t>(combat_->hardpoint_events().size());
    // d. deaths: destroy, death clone object, one Death_Explosions entry (synced pick, #358).
    for (const tc::DeathEvent& d : combat_->deaths()) process_death(mode, d, rng);
    events_.consumed.deaths = static_cast<uint32_t>(combat_->deaths().size());
    release_contents(mode, rng);  // #755: the contents of the hosts that died (here or since the last pass)
    // e. damaged smoke (render attachment).
    for (const tc::SmokeEvent& e : combat_->smoke_events()) {
        const objects::ObjectHandle h = store.find(e.id);
        if (!store.exists(h)) continue;
        const BattleTables::UnitVisuals* vis = visuals_of_type(static_cast<uint32_t>(store.type(h)));
        visuals_.effects.push_back({e.id, vis ? vis->smoke : std::string(), e.percent, frame_});
        ++stats_.smoke;
    }
    // f. ability events.
    records_.engines_restarted_.clear();
    for (const ta::AbilityEvent& e : abilities_->events()) {
        ++stats_.ability_events;
        if (e.kind == ta::AbilityEventKind::Activated) {
            ++stats_.activations;
            records_.story_generics_.push_back({"activate_deployed_ability", -1});  // STY1 t03 (0x4b4d70 case 1) [port: every activation]
        }
        if (e.kind == ta::AbilityEventKind::EnginesOffline)
            if (Unit* u = unit_by_id(e.id)) {
                engine_loops_.engines_offline(e.id, frame_);  // §3.3: both engine loops off
                if (e.value == 1) {  // destroyed: Locomotor_Set_Engines(destroyed = 1), permanent
                    u->engines_offline = true;
                    l1_engines_destroyed(e.id);
                } else {  // disabled by the station-upgrade copy: EngineControl::disable(id, -1) (HARDPOINT_DISABLED §9.1)
                    l1_.disable_engines(e.id, -1.0f, frame_);
                }
            }
        if (e.kind == ta::AbilityEventKind::EnginesOnline)
            if (Unit* u = unit_by_id(e.id)) {  // an ENGINE hardpoint repaired to max (0x393980 -> 0x554640)
                l1_.repair_engines(e.id, frame_);
                u->engines_offline = false;
                records_.engines_restarted_.push_back(e.id);
                engine_loops_.engines_online(e.id, frame_);  // §3.3: idle loop on
            }
        if (e.kind == ta::AbilityEventKind::SpawnObject) spawn_ability_object(mode, e);  // fog follow-up: FOW_REVEAL_PING
        // cu8g t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.3): Saber_Throw's throw snaps the saber holstered (0x635450: suppress, fade 0).
        // cu8k t01 (§2.7 items 1-4): the apply records T (e.point); the throw comes kSaberThrowDelay frames later (anim 0x6c
        // past its half [M]) and spawns the Saber_Name projectile (saber_throw_service); hg_holster_service snaps the saber
        // holstered at the throw, holds the draw while it flies (to the ability's end, resolved by the machine) and snaps
        // drawn only on a real catch. value 0 = the activation failed (the forwarding path's Unhandled): nothing thrown.
        if (e.kind == ta::AbilityEventKind::Unhandled && e.type == ta::kSaberThrow && e.value > 0) {
            SaberThrowState st;
            st.thrower = e.id;
            st.target = e.target;
            st.aim = Vec3{e.point.x, e.point.y, e.point.z};
            st.throw_frame = frame_ + ta::kSaberThrowDelay;
            if (abilities_) abilities_->saber_params(e.id, st.projectile, st.catch_dist);
            std::vector<SaberThrowState>& sabers = hg_.sabers;
            sabers.erase(std::remove_if(sabers.begin(), sabers.end(), [&](const SaberThrowState& x) { return x.thrower == e.id; }),
                         sabers.end());  // a new throw replaces a pending one (as saber_schedule)
            sabers.push_back(st);
            engine_loops_.saber_schedule(e.id, st.throw_frame, 0u, tactical::hangar::EngineLoops::kSaberOpenEnd);
            // r3h t01 (CU8F_T01_T02_T07_RE §2.7 item 1): the apply plays SWORD_THROW (0x6c) one-shot, blend 0.1, speed 3.
            play_battle_clip(e.id, 0x6c, false, 3.0f, 0.1f);
        }
        // S7 t15 A1 (ABILITIES_HARDPOINTS §2.6): every ability end raises signal 0x29, including the Remote_Bomb toss, which
        // ends at its Toss_Anim end (LOB_SOLVER §3.5 step 4).
        if (e.kind == ta::AbilityEventKind::Ended) records_.ability_finished_.push_back(e.id);
        if (e.kind == ta::AbilityEventKind::GravityFieldPower) records_.gravity_power_.push_back({e.id, e.value != 0});  // mcx4 t13
        // S7 t26 (AI_TACTICAL §7.3.3 item 3): DEPLOY raises 0x29 when the deploy (anim 25 -> state 0x19) or undeploy (anim
        // 26 -> state 0) clip ends, at once on a blocked reverse: oi_deploy_sync raises it from the movement deploy
        // events, not the AbilitySystem Deployed event, which fires at the request.
    }
    oi_events(mode);  // OI abilities: ability moves / stops / owner changes, ability spawns, death survivors
    events_.consumed.survivors = static_cast<uint32_t>(combat_->survivor_events().size());  // #360 / #402: read by oi_events step c
    oi_deploy_sync(mode);  // this pass's deploy requests and jetpack swaps
    abilities_->clear_events();
}

void TacticalBattle::consume_hardpoint_event(TacticalMode& mode, const tc::HardpointEvent& e) {
    objects::ObjectStore& store = mode.primary();
    ++stats_.hardpoints_destroyed;
    const objects::ObjectHandle oh = store.find(e.owner);
    if (!store.exists(oh)) return;
    Vec3 at = store.position(oh);
    // battle host: at the hard point's attachment bone (bind pose, BattleCatalog model data; unit centre without it):
    // unit-local (x forward, y left, z up) rotated by the unit's yaw.
    if (combat_->has_unit(e.owner)) {
        const tc::UnitDesc& ud = combat_->data().units[combat_->desc_index(e.owner)];
        if (e.index < ud.hardpoints.size() && ud.hardpoints[e.index] < combat_->data().hardpoints.size()) {
            const auto off = combat_->data().hardpoints[ud.hardpoints[e.index]].attach_offset;
            const Vec3 f = store.facing(oh);
            const float len = dmath::sqrt(f.x * f.x + f.y * f.y);
            const float fx = len > 0.0f ? f.x / len : 1.0f, fy = len > 0.0f ? f.y / len : 0.0f;
            at = Vec3{at.x + fx * off.x - fy * off.y, at.y + fy * off.x + fx * off.y, at.z + off.z};
        }
    }
    spawn_particle(mode, e.explosion_type, at, store.owner(oh));
    if (e.breakoff_type >= 0 && spawn_prop(mode, e.breakoff_type, at, store.facing(oh), store.owner(oh))) ++stats_.props;
}

bool TacticalBattle::has_unconsumed_kill_events() const {
    const auto past = [](size_t size, uint32_t k) { return k != kUnread && k < size; };
    return combat_ && (past(combat_->hardpoint_events().size(), events_.consumed.hardpoints) || past(combat_->deaths().size(), events_.consumed.deaths) ||
                       past(combat_->survivor_events().size(), events_.consumed.survivors));
}

void TacticalBattle::consume_kill_events(TacticalMode& mode, SimRng& rng) {
    // #360 (TACTICAL_GAPS §1.9 [H] Die step 7, ABILITIES_HARDPOINTS §4.9 Die step 5): consume_events' order - hardpoints (step
    // c), deaths (step d), then oi_events' survivors (its step c) - for the events from events_.consumed on (copies: the consumers
    // may add to the lists; what they add stays for the next consumer). A list the running consume_events still reads (a
    // kill from inside it, e.g. oi_events step b's s4_board -> s4_apply) is left to it; at any other time its events would
    // be dropped (the combat tick clears the lists).
    // the unconsumed tail of `list` from mark `k` (none while kUnread); moves `k` to the list's end
    const auto take_unconsumed = [](const auto& list, uint32_t& k) {
        using E = typename std::decay_t<decltype(list)>::value_type;
        if (k == kUnread) return std::vector<E>{};
        std::vector<E> out(list.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(k, list.size())), list.end());
        k = static_cast<uint32_t>(list.size());
        return out;
    };
    const std::vector<tc::HardpointEvent> hardpoints = take_unconsumed(combat_->hardpoint_events(), events_.consumed.hardpoints);
    const std::vector<tc::DeathEvent> deaths = take_unconsumed(combat_->deaths(), events_.consumed.deaths);
    const std::vector<tc::SurvivorEvent> survivors = take_unconsumed(combat_->survivor_events(), events_.consumed.survivors);
    for (const tc::HardpointEvent& e : hardpoints) consume_hardpoint_event(mode, e);
    for (const tc::DeathEvent& d : deaths) process_death(mode, d, rng);
    // #755: a host killed here releases its contents at the next consume_events (callers of this one may hold a Unit*)
    for (const tc::SurvivorEvent& s : survivors) oi_survivor(mode, s);
}

void TacticalBattle::contents_host_died(objects::ObjectId host_galactic, Vec3 at, Vec3 face) {
    if (host_galactic == objects::kNoObjectId) return;
    for (ContainedUnit& c : contained_)
        if (c.state == ContainedState::Inside && c.flagship == host_galactic) {
            c.state = ContainedState::Pending;
            c.at = at;
            c.face = face;
        }
}

bool TacticalBattle::contents_swept(const ContainedUnit& c) const {
    return space_ && retreat_.complete && retreat_.side >= 0 && owner_side(c.owner) == static_cast<uint8_t>(retreat_.side);
}

void TacticalBattle::release_contents(TacticalMode& mode, SimRng& rng) {
    // #755 (0x37a060 [H]): each Pending record, in record order, is created at its host's position and facing. [port] as
    // a new participant of the owner's side, deployed with every member at that point (deployment_.drop_pos / deployment_.drop_face); retail's
    // contents keep their own object, so their order in the object list is not modelled.
    for (size_t i = 0; i < contained_.size(); ++i) {
        if (contained_[i].state != ContainedState::Pending) continue;
        const ContainedUnit c = contained_[i];
        if (contents_swept(c)) {  // #757: released after the post-retreat - removed with the rest of the side
            contained_[i].state = ContainedState::Lost;
            continue;
        }
        contained_[i].state = ContainedState::Released;
        const objects::ObjectHandle g = galaxy_->store().find(c.galactic);
        const size_t before = parts_.size();
        add_participant(g, c.owner, owner_side(c.owner), false, false, false);
        if (parts_.size() == before) continue;  // the galactic unit is gone
        const auto pi = static_cast<uint32_t>(before);
        contained_[i].participant = pi;
        const size_t n = spawn_types(parts_[pi]).size();
        deployment_.drop_pos.assign(n, c.at);
        deployment_.drop_face.assign(n, c.face);
        deploy(mode, pi, rng);
        deployment_.drop_pos.clear();
        deployment_.drop_face.clear();
    }
}

void TacticalBattle::process_death(TacticalMode& mode, const tc::DeathEvent& d, SimRng& rng, bool silent) {
    objects::ObjectStore& store = mode.primary();
    {
        Unit* u = unit_by_id(d.id);
        if (!u || !u->alive) return;  // not a battle unit (dummy targets are invulnerable)
        Vec3 at{}, face{};
        int32_t owner = -1;
        DeathMotion motion;
        // remove_unit (#820, RemovalCause::Death): dead, hangars, [the death handler's records], the store object, hover,
        // movement, damage tracking, [the death effects], the container.
        remove_unit(mode, *u, RemovalCause::Death, [&] {
            // battle host: object removal record (death)
            bt_.record_removal({store.owner(u->h), u->type, u->container != kNoContainer ? teams_.containers[u->container].type : u->type, false});
            at = store.position(u->h);
            face = store.facing(u->h);
            owner = store.owner(u->h);
            if (!silent && !contained_.empty() && u->participant < parts_.size())  // #755: Die only (0x37a060)
                contents_host_died(parts_[u->participant].galactic_id, at, face);
            int32_t killer = -1;  // the killer's player (-1 when the killer is unknown or gone)
            if (const Unit* k = d.killer != tc::kNoObject ? unit_by_id(d.killer) : nullptr; k && store.alive(k->h))
                killer = store.owner(k->h);
            if (callbacks_.scoring_death) callbacks_.scoring_death(u->h, killer);  // Tactical_Unit_Destroyed_Event while the object is still in the store
            // #574 (Die 0x39bdb0 -> 0x392600 [H]): the Bounty_On_Faction kill bounty; a silent removal (Remove_From_World) does
            // not reach the death handler
            if (!silent) pay_kill_bounty(mode, *u, killer);
            if (!silent) store.set_health(u->h, 0.0f);  // storyb t17 (STORYB_T17 §3.1 [H]): Die sets health 0 before the kill
            victory_.deaths.push_back(u->id);  // the victory monitor sees this tick's deaths in this order
            motion = death_motion(*u);    // #357: the clone's V and orientation, before the mover goes
        }, [&] { death_effects(mode, *u, d, rng, silent, at, face, owner, motion); });
    }
}

// process_death's effects once the unit has left its systems (remove_unit's before_container step): the death count, the
// death clone / corpse, Death_Explosions, the animation, the presentation record.
void TacticalBattle::death_effects(TacticalMode& mode, Unit& unit, const tc::DeathEvent& d, SimRng& rng, bool silent, Vec3 at, Vec3 face,
                                   int32_t owner, const DeathMotion& motion) {
    objects::ObjectStore& store = mode.primary();
    {
        Unit* u = &unit;
        ++stats_.deaths;
        // Die step 8 clone (0x29f270, legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.1 / §1.6 [H]): every tactical death with kind != 15
        // makes one - the picked Death_Clone type, else the dying type itself - at the dying object's transform,
        // owned by its player, with +0x3a0 |= 0xc0 (TacticalMode::spawn_death_clone; the store's active()
        // searches skip it), carrying the death sequence (anim: the clone's own, by the killing kind). the
        // infantry corpse path takes no object (death_clone_corpse_path).
        objects::ObjectHandle ch{};
        bool corpse_path = false;
        // mcx4 tac2 (MCX4_T10_RE_ANSWERS §16 / §18, 0x29f270 [H]): a dying Infantry type's clone (either path) persists for
        // Override_Death_Persistence_Duration (the clone's DEATH data +0x30), not the clone type's own duration.
        const float override_persist = catalog_->override_death_persistence();  // ledger: consumes GameConstants.Override_Death_Persistence_Duration
        const float* persist = infantry_type(u->type) ? &override_persist : nullptr;
        if (d.death_clone >= 0) {
            corpse_path = death_clone_corpse_path(u->type, d.death_clone, d.clone_key);
            if (!corpse_path) ch = spawn_death_clone(mode, d.death_clone, at, face, owner);
            if (ch) ++stats_.death_clones;
        }
        // the clone's DeathBehavior (spin-away, death clip, Remove_Upon_Death, persistence, fade) is planned
        // here from data and the battle removes the clone object at the planned frame - identical with and without the
        // animation service, which only plays the planned clip (schedule_death_clone).
        const bool carried_by_clone = static_cast<bool>(ch);
        // #358: phase 0 (one Death_Explosions entry) is the DeathBehavior holder's (0x58cdb0 -> 0x58cf90 [H]): the clone's,
        // spawned by schedule_death_clone after the clone's death plan and before a remove-at-once deletion (phase 2, #221);
        // the corpse path's clone type below, after its death sequence. [port, tier 3] A death without a clone (kind 15, death
        // clones off, a failed spawn) spawns the dying type's here, as before #358.
        if (!silent && !ch && !corpse_path) spawn_death_explosion_start(mode, u->type, at, owner, rng, false);
        if (ch) schedule_death_clone(mode, ch, u->id, d.death_clone, d.kind, rng, persist, motion);
#ifdef ALAMO_SIM_HAVE_ANIM
        {  // R3 anim: death clip / corpse of the unit (unless a clone carries it), or the infantry corpse path
            bool carried = carried_by_clone || silent;  // s78n t12 review: a silent removal plays no death clip
            // #359 (gap 20, [port] as "with a Death_Clone the original plays no death clip"): the corpse path carries the death
            // even when the clone type has no animated model (nothing stays then).
            if (!ch && corpse_path) {
                hooks_->anim_corpse_clone(u->id, d.death_clone, d.kind, persist);
                carried = true;
            }
            hooks_->anim_death(u->id, carried, d.kind, d.death_clone < 0 ? std::optional<bool>(d.spin_away) : std::nullopt);
        }
#else
        (void)carried_by_clone;
#endif
        if (!silent && corpse_path) spawn_death_explosion_start(mode, static_cast<uint32_t>(d.death_clone), at, owner, rng, false);  // #358
        // #327 t06: the death for the presentation (Unit_Lost, the clone's Start_Die), late and between-tick deaths too.
        if (!silent) {
            rm_note(u->id, RemovalStep::Presented);
            present_unit_died(owner, u->id, u->type, d.death_clone, ch ? store.id(ch) : objects::kNoObjectId, at);
        }
    }
}

// --- fog follow-up: S9 SpawnObject (FOW_REVEAL_PING, FOG_OF_WAR §3.3): the record's Spawned_Object_Type at the
// target's position (the user's when the target is gone) for the user's owner. The shipped ping projectiles have
// Max_Speed 0 / no flight distance and detonate at once [M]: the object lives one tick (PARTICLE-style expiry) and
// reveals through its REVEAL behaviour meanwhile (fog_ping). It consumes an object id.
void TacticalBattle::spawn_ability_object(TacticalMode& mode, const ta::AbilityEvent& e) {
    const ta::UnitAbilityRecord* r = abilities_->record(e.id, e.type);
    if (!r || r->spawned_object_type.empty()) return;
    const objects::TypeIndex t = catalog_->types().raw().find(r->spawned_object_type);
    if (t == objects::kNone || t >= catalog_->types().size()) return;
    objects::ObjectStore& store = mode.primary();
    const objects::ObjectHandle user = store.find(e.id);
    objects::ObjectHandle at = store.find(e.target);
    if (!store.alive(at)) at = user;
    if (!store.alive(at)) return;
    const objects::ObjectHandle h =
        spawn_prop(mode, static_cast<int32_t>(t), store.position(at), store.facing(at), store.exists(user) ? store.owner(user) : -1);
    if (!h) return;
    visuals_.particles.push_back({store.id(h), h, frame_ + 1});
    fog_ping(store.id(h));
}

// --- end fog follow-up ---

// --- OI tactical: crush (MOVEMENT.md 5.5) - 1,000,000 damage of the crusher type's Squash_Damage_Type ---
// r3g t05 (MOVEMENT §5.5, S9_DEATH_CLONE_SHIELDS §1.4): Squash_Damage_Type (type +0x36c) is a tDamageType, the kill's kind
// (the Death_Clone key), not a Damage_Types armour row. The type reset 0x367250 writes 14 (Damage_Crush) as its default,
// so every crusher without the tag kills through the victim's Damage_Crush clones (21 FoC types, Specific_Death_Anim_Type
// Crushed). No armour row (Take_Damage without a projectile).
void TacticalBattle::oi_apply_crush(uint32_t frame) {
    constexpr uint8_t kKindCrush = 14;  // Damage_Crush
    const objects::GameObjectTypes& types = catalog_->types();
    for (const mv::CrushEvent& e : events_.oi_crush) {
        const Unit* cr = unit_by_id(e.crusher);
        if (!cr || !combat_->alive(e.victim)) continue;
        tc::DamageRequest r;
        r.victim = e.victim;
        r.amount = mv::kCrushDamage;
        r.source = e.crusher;
        r.kind = kKindCrush;
        if (!types.get_string(cr->type, objects::tags::Squash_Damage_Type).empty()) {
            const int32_t k = types.get(cr->type, objects::tags::Squash_Damage_Type);
            if (k >= 0 && k <= 0xff) r.kind = static_cast<uint8_t>(k);
        }
        combat_->take_damage(r, frame);
    }
    events_.oi_crush.clear();
}

// --- end OI tactical ---

// DeathBehavior of a death clone object (ANIM_PARTICLES §A.7 death / corpse rows, TACTICAL_GAPS §1.9 [H]):
// spin-away decision, death clip (Specific_Death_Anim_Type / _Index, by damage kind), removal at once (no clip, no spin,
// Remove_Upon_Death), else the corpse countdown (death clip length, Death_Persistence_Duration < 0 = forever, then
// Death_Fade_Time) - anim::plan_death, with the clip data of the clone's model read from the files (the clip length is
// sim-visible, §A.8). The draws (spin float, random variant) happen here, at the spawn, in the sim's draw order, with or
// without the animation service; the service plays the planned clip and draws nothing more for the clone. [port] The
// original runs this in the clone's DEATH behaviour (0x58cdb0 / 0x58d430) and removes the object there; the port keeps
// the removal frame with the battle so a headless run removes the same objects on the same frame as alamo_game.
bool TacticalBattle::infantry_type(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return false;
    if (!queries_.infantry_category) {
        const auto m = types.enums().get(objects::EnumId::GameObjectCategory).lookup("Infantry");
        queries_.infantry_category = m ? static_cast<uint64_t>(*m) : ~uint64_t{0};
    }
    return *queries_.infantry_category != ~uint64_t{0} && (types.get(type, objects::tags::CategoryMask) & *queries_.infantry_category) != 0;
}

void TacticalBattle::schedule_death_clone(TacticalMode& mode, objects::ObjectHandle clone, objects::ObjectId dying, int32_t clone_type, uint8_t kind, SimRng& rng,
                                          const float* persistence_override, const DeathMotion& motion) {
    const auto t = static_cast<objects::TypeIndex>(clone_type);
#ifdef ALAMO_SIM_HAVE_ANIM
    SimAnimation* src = anim_ ? anim_ : visuals_.clone_models;
    if (!src && catalog_->files()) {
        if (!own_clone_models_) own_clone_models_ = std::make_unique<SimAnimation>(catalog_->types(), *catalog_->files());
        src = own_clone_models_.get();
    }
    anim::DeathParams dp = anim::death_params(anim::type_anim_params(catalog_->types(), t, mode.kind()));
    if (persistence_override) dp.persistence_seconds = *persistence_override;  // mcx4 tac2: 0x29f270 Infantry override
    const anim::DeathPlan plan = src ? src->plan_clone_death(t, mode.kind(), kind, rng, persistence_override)
                                     : anim::plan_death(nullptr, dp, kind, rng);
    const bool remove_now = plan.remove_now, forever = plan.forever, spin = plan.spin;
    uint64_t lifetime = plan.lifetime;
    // #221: the DEATH service 0x58d430 deletes a clone whose Death_Explosions_End is not empty at once when its
    // persistence ends: no Death_Fade_Time (the spin-away countdown has none to drop).
    if (!remove_now && !forever && !plan.spin && !catalog_->types().get(t, objects::tags::Death_Explosions_End).empty()) {
        const uint64_t fade = anim::seconds_to_frames(dp.fade_seconds);
        lifetime = lifetime > fade ? lifetime - fade : 0;
    }
#else
    // [port] a build without engine/anim has no clip data and no spin-away: Remove_Upon_Death -> at once, else
    // Death_Persistence_Duration (< 0 forever, default) + Death_Fade_Time (default 0.25 s), int(30 x s) each.
    (void)rng, (void)kind, (void)motion;
    const objects::GameObjectTypes& types = catalog_->types();
    const auto seconds = [&types, t](const objects::FloatTag& field, float def) {
        return types.get_string(t, field).empty() ? def : types.get(t, field);
    };
    const auto frames = [](float s) { return s > 0.0f ? uint64_t{static_cast<uint32_t>(frames_trunc(s * 30.0f))} : uint64_t{0}; };
    const bool remove_now = types.get(t, objects::tags::Remove_Upon_Death);
    const float persist = persistence_override ? *persistence_override : seconds(objects::tags::Death_Persistence_Duration, -1.0f);
    const bool forever = !remove_now && persist < 0.0f;
    // #221: no Death_Fade_Time for a clone with a Death_Explosions_End list (as the anim build above).
    const bool end_list = !types.get(t, objects::tags::Death_Explosions_End).empty();
    const uint64_t lifetime = frames(persist) + (end_list ? uint64_t{0} : frames(seconds(objects::tags::Death_Fade_Time, 0.25f)));
    const bool spin = false;
#endif
    // #358 (0x58cdb0 [H]): the clone's DeathBehavior Initialise plays its death clip and makes the spin draw (the plan
    // above), then runs 0x58cf90 phase 0 (phase 1 when spinning), then deletes a clone without a clip (phase 2 below).
    {
        const objects::ObjectStore& st = mode.primary();
        spawn_death_explosion_start(mode, static_cast<uint32_t>(clone_type), st.position(clone), st.owner(clone), rng, spin);
    }
    // #357: a spin-away is removed by its wreck's service (0x58d430), never at once and never by a countdown.
    if (!spin && (remove_now || (!forever && lifetime == 0))) {
        spawn_death_explosion_end(mode, clone, rng);  // #221: the deletion runs phase 2
        mode.destroy(clone);
        ++stats_.death_clones_removed;
        return;
    }
    uint32_t at = kForeverFrame;
    if (!forever && !spin) at = lifetime >= static_cast<uint64_t>(kForeverFrame - 1u - frame_) ? kForeverFrame - 1u : frame_ + static_cast<uint32_t>(lifetime);
    visuals_.death_clones.push_back({mode.primary().id(clone), clone, at});
    register_clone_obstacle(mode, clone, clone_type);  // s78n t20 batch 1
    if (spin) {  // #357: the wreck (0x29f270 writes V; the clone starts at the dying object's orientation)
        const objects::ObjectStore& st = mode.primary();
        SpinWreck w;
        w.id = st.id(clone);
        w.h = clone;
        w.v = motion.v;
        w.roll = motion.roll;
        w.pitch = motion.pitch;
        w.born = frame_;
        w.yaw = yaw_of(st.facing(clone));
        if (w.yaw < 0.0f) w.yaw += 360.0f;
        visuals_.spin_wrecks.push_back(std::move(w));
    }
#ifdef ALAMO_SIM_HAVE_ANIM
    hooks_->anim_clone(clone, dying, kind, &plan);
#endif
}

// s78n t20 batch 1 (MOVEMENT §5.4.5 item 2, §5.2 item 4): the clone is in the land layer as an object without a locomotor
// (obj +0x333 = -1): never Moving, never a checker, the obstacle b of the movers' collision records. Its footprint is
// its type's (Custom_Hard_X/YExtent x Scale_Factor, else the radius; UnitCollisionClass through Variant_Of_Existing_Type).
// [port] registered only on land and only for clones that stay (a Remove_Upon_Death clone is destroyed before). s78n t23
// step 0: also a Proximity_Mine created by an ability (oi_spawn_unit, the battle unit's death removes it); not yet a
// resting Proj_Remote_Bomb (a CombatSystem projectile, no battle object).
void TacticalBattle::register_clone_obstacle(TacticalMode& mode, objects::ObjectHandle clone, int32_t clone_type) {
    if (space_ || !movement_ || clone_type < 0) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const auto t = static_cast<objects::TypeIndex>(clone_type);
    if (t >= types.size() || !types.get(t, objects::tags::IsDeathCloneObstacle)) return;
    mv::UnitDesc md = mv::unit_desc_from_type(types, t);
    if (md.collision_class < 0) return;
    const objects::ObjectStore& store = mode.primary();
    const Vec3 pos = store.position(clone), face = store.facing(clone);
    md.id = store.id(clone);
    md.pos = {pos.x, pos.y};
    md.z = pos.z;
    md.yaw_deg = yaw_of(face);
    md.owner = store.owner(clone);
    md.no_locomotor = true;
    md.death_clone_obstacle = true;
    // the locomotor-side data of the variant's base type does not apply (the clone's behaviours were stripped)
    md.locomotor = mv::LocomotorKind::Default;
    md.crusher = md.supercrusher = false;
    md.turret = false;
    md.hover_height = 0.0f;
    md.uses_multiple_locomotors = md.has_secondary_locomotor = false;
    mv_type_extents(md, t);
    movement_->add_unit(md);
}

void TacticalBattle::kill_pushed_clones(TacticalMode& mode, SimRng& rng) {
    if (space_ || !movement_ || movement_->push_kills().empty()) return;
    // 0x391310(b, 1): the clone dies by the normal death. [port] it is destroyed here (its own death plan ends at once;
    // a clone has no death clone of its own), and leaves the movement system and the battle's clone list.
    const std::vector<objects::ObjectId> ids(movement_->push_kills().begin(), movement_->push_kills().end());
    objects::ObjectStore& store = mode.primary();
    for (const objects::ObjectId id : ids) {
        movement_->remove_unit(id);
        const auto it = std::find_if(visuals_.death_clones.begin(), visuals_.death_clones.end(), [id](const TimedObject& o) { return o.id == id; });
        if (it == visuals_.death_clones.end()) continue;
        if (store.alive(it->h)) {
            spawn_death_explosion_end(mode, it->h, rng);  // #221: the deletion runs phase 2
            mode.destroy(it->h);
            ++stats_.death_clones_removed;
        }
        visuals_.death_clones.erase(it);
    }
    drop_gone_wrecks(store);  // #357
}

void TacticalBattle::remove_death_clones(TacticalMode& mode, SimRng* due_rng) {
    // Due clones go at their planned frame; at the battle's end (all) every clone left - forever ones included - goes with
    // it [port]: the tactical store is dropped when the mode pops (BT §3.1), and nothing of a clone (a removing object, no
    // battle unit) reaches the galactic write-back (units / participants only), the removal records or a later save.
    // #221: a due clone's deletion spawns its Death_Explosions_End entry (spawn_death_explosion_end). [port] The battle's
    // end spawns none: retail's mode pop runs the same destructor, but what it would create is dropped with the store in
    // the same teardown, never simulated or seen; the port takes no draw and no object id there (recorded on #221).
    const bool all = due_rng == nullptr;
    objects::ObjectStore& store = mode.primary();
    size_t w = 0;
    for (size_t i = 0; i < visuals_.death_clones.size(); ++i) {
        if (all || frame_ >= visuals_.death_clones[i].frame) {
            if (store.alive(visuals_.death_clones[i].h)) {
                if (due_rng) spawn_death_explosion_end(mode, visuals_.death_clones[i].h, *due_rng);
                mode.destroy(visuals_.death_clones[i].h);
                ++stats_.death_clones_removed;
            }
            if (movement_) movement_->remove_unit(visuals_.death_clones[i].id);  // s78n t20 batch 1 (a registered clone obstacle)
            continue;
        }
        visuals_.death_clones[w++] = visuals_.death_clones[i];
    }
    visuals_.death_clones.resize(w);
    drop_gone_wrecks(store);  // #357: a wreck goes with its clone
}

void TacticalBattle::expire_objects(TacticalMode& mode, SimRng& rng) {
    service_spin_wrecks(mode, rng);   // #357: an ended wreck is due now
    remove_death_clones(mode, &rng);  // refixf t04
    objects::ObjectStore& store = mode.primary();
    size_t w = 0;
    for (size_t i = 0; i < visuals_.particles.size(); ++i) {
        if (frame_ >= visuals_.particles[i].frame) {
            if (store.alive(visuals_.particles[i].h)) store.destroy(visuals_.particles[i].h);
            continue;
        }
        visuals_.particles[w++] = visuals_.particles[i];
    }
    visuals_.particles.resize(w);
    follow_hit_particles(store);  // #733
    // Dummy targets: removed once no unit holds a pending ability on them (or after dummy_lifetime) [port].
    w = 0;
    for (size_t i = 0; i < visuals_.dummies.size(); ++i) {
        const TimedObject d = visuals_.dummies[i];
        bool used = frame_ <= d.frame;
        if (!used && frame_ < d.frame + cfg_.dummy_lifetime)
            for (const Unit& u : units_)
                used = used || (u.alive && !u.retreated && abilities_->pending_target(u.id) == d.id);
        if (used) {
            visuals_.dummies[w++] = d;
            continue;
        }
        abilities_->remove(d.id);
        if (store.alive(d.h)) store.destroy(d.h);
    }
    visuals_.dummies.resize(w);
}

// The combat_pre sync (S10, PERF_AUDIT_2026-11-07): each movable unit's position, facing and the movement-derived combat
// flags into the combat system, before the combat tick (SP5: the services graph's "combat_sync" service).
// SP5 (per-index writes): every write goes to the unit's own combat entry and every read is const (movement views, the
// store, abilities, the animation models, fighter records), so the units run in parallel; the swap-back signals (0x29) are
// marked per unit and appended in unit order afterwards, as the serial loop appended them.
void TacticalBattle::combat_sync(const objects::ObjectStore& store) {
    const auto n = static_cast<uint32_t>(units_.size());
    std::vector<uint8_t> swapped_back(n, 0);
    refresh_script_control();  // serial; the parallel body only reads story_state_.script_ctl
    const bool scripted = !story_state_.script_ctls.empty() && story_state_.script_ctl.size() == n;
    const auto body = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (scripted && u.alive && !u.retreated && combat_->has_unit(u.id)) {
                // Prevent_All_Fire (derived flag, also for structures) and Set_Cannot_Be_Killed (the combat death gate)
                combat_->set_flag(u.id, tc::kUnitScriptNoFire, story_state_.script_ctl[i].no_fire);
                combat_->set_flag(u.id, tc::kUnitCannotDie, story_state_.script_ctl[i].cannot_die);
                combat_->set_flag(u.id, tc::kUnitInLimbo, story_state_.script_ctl[i].limbo);  // Set_In_Limbo (+0x3a7 alone)
            }
            if (!u.alive || u.retreated || !u.movable) continue;
            combat_->set_position(u.id, tv(store.position(u.h)));
            const mv::UnitView mvv = movement_->view(u.id);
            combat_->set_facing(u.id, tv(facing_of_yaw(mvv.yaw)));
            // S7 t14 (MOVEMENT §3.1.1 step 6): the locomotor swap disables TARGETING / WEAPON / SPECIAL_WEAPON for the jetpack
            // flight and enables them on the swap back. The swap runs inside MovementSystem (orders, the JET_PACK ability, the
            // jetpack's state 0x16), so the flag mirrors the active locomotor here, before every combat tick.
            // S7 t15 A1: the swap back then raises "unit ability finished" (signal 0x29: task-force event 19, the blocking
            // Activate_Ability); the flag still set from the previous tick marks it.
            if (!mvv.secondary_locomotor && (combat_->flags(u.id) & tc::kUnitWeaponsSuspended) != 0) swapped_back[i] = 1;
            combat_->set_flag(u.id, tc::kUnitWeaponsSuspended, mvv.secondary_locomotor);
            // S8 t11 (TACTICAL_COMBAT §3.1.1 "Gate details" step 6): fighter Idle (0x1C), and Walk Stopped (0x16) on a locomotor
            // whose vf +0x240 is true (Flying, JetPack, LandBomber; [port] Starship: the port's space locomotors keep no 0x16).
            // ROCKET_ATTACK in any Unit_Abilities_Data entry ("ROCKET_ATTACK detection").
            const bool air = mvv.locomotor == mv::LocomotorKind::Flying || mvv.locomotor == mv::LocomotorKind::Jetpack ||
                             mvv.locomotor == mv::LocomotorKind::LandBomber;
            combat_->set_flag(u.id, tc::kUnitFighterIdle, mvv.loco_state == mv::LocoState::FighterIdle);
            // mcx4 t10 (MCX4_T10_RE_ANSWERS §6 / §18): the fighter states write the out-of-combat defence entry (the
            // type's Out_Of_Combat_Defense_Adjustment in Moving / Idle / Dead_Stop, 0 in Idle_Combat / Directed_Combat).
            if (const mv::LocoState ls = mvv.loco_state; ls >= mv::LocoState::FighterMoving && ls <= mv::LocoState::FighterDeadStop)
                combat_->set_out_of_combat(u.id, ls != mv::LocoState::FighterIdleCombat && ls != mv::LocoState::FighterDirectedCombat);
            combat_->set_flag(u.id, tc::kUnitHoverRest, air && mvv.loco_state == mv::LocoState::WalkStopped);
            // s78n t20 batch 2 (MOVEMENT §5.3 "Hover in full"): a Hover_Height unit raised (state 1) - melee attackers refuse it
            combat_->set_flag(u.id, tc::kUnitHoverRaised, movement_->hover_state(u.id) == 1);
            combat_->set_flag(u.id, tc::kUnitRocketAttack, abilities_ && abilities_->is_active(u.id, 11));
            // s78f t03 (TACTICAL_COMBAT §3.1.1 "Targeting states"): the locomotor is moving, and the model has an Attack clip
            // (0x397ae0(obj, 5)): a moving land unit without TURRET fires only without one. #1205: "moving" is 0x39ade0 =
            // locomotor vf +0x1c0(0). For the base, Walk, Bike, Team, team container, Starship, SimpleSpace and Fighter
            // vtables that is 0x42cbd0 -> 0x5569f0(obj +0xa8, 0): the path stack (+0x138..+0x140, 0x70-byte entries) is not
            // empty [M], an order in progress (has_goal), not speed. A unit an attack order just stopped still coasts for a
            // frame, and counting that as moving fired it once at a target behind it. Team infantry asks its container
            // (0x62c980), whose view has_goal already reports. Flying (0x63c290), JetPack (0x640ff0) and LandBomber
            // (0x645ba0) override it with formation / hover-state tests the port does not model: [port] they keep "an
            // order in progress or speed" (`air` is exactly those three).
            combat_->set_flag(u.id, tc::kUnitMoving, mvv.has_goal || (air && mvv.speed > 0.0f));
            bool attack_clip = false;
#ifdef ALAMO_SIM_HAVE_ANIM
            if (const anim::AnimWorld* w = hooks_ ? hooks_->world() : nullptr)
                if (const anim::AnimModel* m = w->contains(u.id) ? w->model(u.id) : nullptr) attack_clip = m->variant_count(anim::kAnimAttack) > 0;
#endif
            combat_->set_flag(u.id, tc::kUnitAttackClip, attack_clip);
            // S8 t17 (FIGHTER_FLYING §4.10 A / B): a squadron member shares its squadron's team target; a fighter whose
            // formation record exists scans R + Rr (fighter_scan_range).
            if (space_) {
                const bool member = u.container < teams_.containers.size() && movement_->fighter_squad(teams_.containers[u.container].id);
                combat_->set_share_group(u.id, member ? teams_.containers[u.container].id : tc::kNoObject);
                combat_->set_flag(u.id, tc::kUnitScanQuery,
                                  mvv.locomotor == mv::LocomotorKind::Fighter && fighter_formation(fighter_key(u)) != nullptr);
            }
        }
    };
    if (services_.tick.pf && n >= services_.parallel_min) (*services_.tick.pf)(n, kSvcParallelGrain, body);
    else body(0, n);
    for (uint32_t i = 0; i < n; ++i)
        if (swapped_back[i]) records_.ability_finished_.push_back(units_[i].id);
}

// S7 t27 (MOVEMENT §3.1.1 step 6): the swap back raises signal 0x29 at once. The combat_pre loop sees the swaps of the
// movement tick; a swap back later in the tick (after that loop: ability events, orders, queues) is reported here, in the
// same tick, and the flag cleared so the next combat_pre loop does not report it again.
// SP5 (per-index writes): each unit's flag is its own combat entry; the signals are appended in unit order afterwards.
void TacticalBattle::late_swap_back_signals() {
    if (!movement_ || !combat_) return;
    const auto n = static_cast<uint32_t>(units_.size());
    std::vector<uint8_t> back(n, 0);
    const auto body = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (!u.alive || u.retreated || !u.movable || !combat_->has_unit(u.id)) continue;
            if ((combat_->flags(u.id) & tc::kUnitWeaponsSuspended) == 0 || movement_->view(u.id).secondary_locomotor) continue;
            back[i] = 1;
            combat_->set_flag(u.id, tc::kUnitWeaponsSuspended, false);
        }
    };
    if (services_.tick.pf && n >= services_.parallel_min) (*services_.tick.pf)(n, kSvcParallelGrain, body);
    else body(0, n);
    for (uint32_t i = 0; i < n; ++i)
        if (back[i]) records_.ability_finished_.push_back(units_[i].id);
}

// ---- signal 0xb (AI_TACTICAL §7.3.3 item 2, A1_READINGS §33.3) ----------------------------------------------

uint32_t TacticalBattle::add_order_replaced_listener(OrderReplacedListener fn) {
    const uint32_t token = callbacks_.next_listener_token++;
    callbacks_.order_replaced_listeners.emplace_back(token, std::move(fn));
    return token;
}

void TacticalBattle::remove_order_replaced_listener(uint32_t token) {
    callbacks_.order_replaced_listeners.erase(std::remove_if(callbacks_.order_replaced_listeners.begin(), callbacks_.order_replaced_listeners.end(),
                                                   [token](const auto& l) { return l.first == token; }),
                                    callbacks_.order_replaced_listeners.end());
}

void TacticalBattle::raise_order_replaced(std::span<const objects::ObjectId> ids) {
    if (callbacks_.order_replaced_listeners.empty()) return;
    const std::vector<std::pair<uint32_t, OrderReplacedListener>> ls = callbacks_.order_replaced_listeners;  // a listener may unsubscribe
    for (const objects::ObjectId id : ids)
        for (const auto& l : ls)
            if (l.second) l.second(id);
}

bool TacticalBattle::ability_raises_order_replaced(uint8_t ability) {
    // 0x570a50 / 0x220ed0: 2 3 5 6 13 15 16 17 18 20 21 22 27 31 32 34 37 38 39 41 45 46 50 51 52 53 55 58 59 64 66 67 69 71 73 74
    static constexpr uint8_t kIds[] = {2,  3,  5,  6,  13, 15, 16, 17, 18, 20, 21, 22, 27, 31, 32, 34, 37, 38,
                                       39, 41, 45, 46, 50, 51, 52, 53, 55, 58, 59, 64, 66, 67, 69, 71, 73, 74};
    return std::find(std::begin(kIds), std::end(kIds), ability) != std::end(kIds);
}

// ---- commands / owner ---------------------------------------------------------------------------------------------

std::vector<objects::ObjectId> TacticalBattle::owned_ids(const TacticalMode& mode, uint8_t player, const std::vector<uint32_t>& wire) const {
    std::vector<objects::ObjectId> out;
    const objects::ObjectStore& store = mode.primary();
    for (uint32_t w : wire) {
        if (w == cmd::kNoObject || w > 0x7FFFFFFFu) continue;
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(w));
        if (!store.active(h) || store.owner(h) != static_cast<int32_t>(player)) continue;
        const objects::ObjectId id = store.id(h);
        if (!abilities_->has_object(id) || std::find(out.begin(), out.end(), id) != out.end()) continue;
        out.push_back(id);
    }
    return out;
}

// [port: Gabriel] queueable unit actions: a queued ability command appends one Ability entry per eligible user
// (idle users with an empty queue run it at once, as one command); a plain one clears its users' queues first.
// the battle's one validate-and-apply order entry (tactical_battle.hpp apply_order). The unit orders are the
// player's order API (formerly the switch of apps/game route_battle_order); everything else is handle_command's.
cmd::RejectReason TacticalBattle::apply_order(TacticalMode& mode, uint8_t player, const cmd::EventData& ev,
                                              std::span<const objects::ObjectId> selection, SimRng& rng, AiOrderIssuer* ai) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (ai) return ai_order(mode, player, ev, *ai, rng);  // #147: the AI's rules (they pass the rest back here)
#else
    (void)ai;
#endif
    const auto finite = [](float f) { return f - f == 0.0f; };
    // Wire ids -> object ids (kNoObject / out-of-range ids dropped); the order_* functions filter ownership.
    const auto ids_of = [](const std::vector<uint32_t>& wire) {
        std::vector<objects::ObjectId> out;
        out.reserve(wire.size());
        for (const uint32_t w : wire)
            if (w != cmd::kNoObject && w <= 0x7FFFFFFFu) out.push_back(static_cast<objects::ObjectId>(w));
        return out;
    };
    const auto target_id = [](uint32_t w) {
        return (w == cmd::kNoObject || w > 0x7FFFFFFFu) ? objects::kNoObjectId : static_cast<objects::ObjectId>(w);
    };
    const std::vector<objects::ObjectId> sel(selection.begin(), selection.end());
    // legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §3.2: the move events' 8-bit flags go unchanged into MoveOrder::flags; attack-move (orders
    // kept) = flag 0x01. Units: the event's list when it has one (MoveToPositionFacing / Facing), else the selection.
    const auto move = [&](const std::vector<objects::ObjectId>& list, float x, float y, float facing, bool switch_locomotor) {
        if (!finite(x) || !finite(y)) return R::InvalidPosition;
        const uint8_t flags = static_cast<uint8_t>(ev.u("flags") & 0xFFu);
        const bool attack_move = (flags & mv::kMoveFlagAttackMove) != 0;
        const float face = finite(facing) ? facing : mv::kNoFacing;
        // [port] fleet groups: the selected members of locked groups move as blocks to their slots; the rest move as usual.
        std::vector<objects::ObjectId> rest;
        uint32_t blocks = 0;
        fleet_order_move(mode, player, list, x, y, rng, face, attack_move, ev.queued(), flags, rest, blocks);
        fleet_interrupt(rest);
        if (blocks > 0 && rest.empty()) return R::None;
        R r = order_move(mode, player, rest, x, y, rng, face, attack_move, ev.queued(), flags, switch_locomotor);
        if (blocks > 0 && r == R::InvalidUnit) r = R::None;  // the locked groups moved; the rest had nothing to order
        return r;
    };
    const auto units_or_selection = [&] { return ev.ids("units").empty() ? sel : ids_of(ev.ids("units")); };
    // MoveToRay / MoveToRayFacing: a = camera ray origin, b = that ray's intersection with the move plane (space: z = 0,
    // done by the UI, spec §2.2); the destination is b as sent (its quantised z is not re-intersected).
    switch (ev.type()) {
        case T::MoveToPosition:  // the 1-bit swaps Uses_Multiple_Locomotors units first (MOVEMENT §6.2)
            return move(sel, ev.f("x"), ev.f("y"), mv::kNoFacing, ev.u("switch_locomotor") != 0);
        case T::MoveToPositionFacing:  // id 47: point + final facing (angle in degrees), units list (empty: the selection)
            return move(units_or_selection(), ev.f("x"), ev.f("y"), ev.f("angle"), false);
        case T::MoveToRay:  // id 14
            return move(sel, ev.f("bx"), ev.f("by"), mv::kNoFacing, false);
        case T::MoveToRayFacing:  // id 19: the anchor's ray + plane point, final facing
            return move(sel, ev.f("bx"), ev.f("by"), ev.f("angle"), false);
        case T::Facing:  // id 20: rotate only (a land drag that started on a selected unit; Lua Turn_To_Face)
            return order_facing(mode, player, units_or_selection(), ev.f("angle"), rng);
        case T::MoveToObject:
        case T::Escort: {
            const std::vector<objects::ObjectId> list =
                (ev.type() == T::MoveToObject && !ev.ids("movers").empty()) ? ids_of(ev.ids("movers")) : sel;
            fleet_interrupt(list);  // [port] fleet groups: another order ends the block move
            return order_move_to_object(mode, player, list, target_id(ev.u("target")), rng, false, ev.queued());
        }
        case T::Attack: {
            const std::vector<objects::ObjectId> list = ev.ids("attackers").empty() ? sel : ids_of(ev.ids("attackers"));
            // Attack ref2 = 1 + HardPointType (legacy docs/re/COMMANDS.md 2): the target's first targetable hard point of that type.
            const objects::ObjectId target = target_id(ev.u("target"));
            const uint32_t ref2 = ev.u("ref2");
            const int32_t hp = ref2 > 0 ? first_hardpoint_of_type(target, static_cast<int32_t>(ref2) - 1) : -1;
            // flag0 ("double", movement byte +0x5d) and flag1 (Ctrl: the approach move's flags = 0x01) have no consumer in
            // movement / combat yet [port]: not carried.
            fleet_interrupt(list);  // [port] fleet groups
            return order_attack(mode, player, list, target, rng, hp, ev.queued());
        }
        case T::StopMovement:
            fleet_interrupt(sel);  // [port] fleet groups
            return order_stop(mode, player, sel);
        case T::Reinforce: {  // the reinforcement pad + drop point (TacticalHud BeginReinforcement -> reinforce_event)
            const uint32_t key = ev.u("unit");
            if (key == cmd::kNoObject || key > 0x7FFFFFFFu) return R::InvalidUnit;
            return order_reinforce(mode, player, static_cast<objects::ObjectId>(key), ev.f("x"), ev.f("y"), rng);
        }
        case T::Retreat:  // the retreat dialog's confirm (GameScreens): the retreat coordinator (BT 3.4)
            // trl2 t04 (MCX4_PRES_RE_ANSWERS_2 Q4.2): request 0 = the cancel (RetreatEvent flag -> slot 15, by_player 1).
            if (ev.u("request") == 0) return cancel_retreat(static_cast<int32_t>(player), true) ? R::None : R::NotAllowed;
            return request_retreat(static_cast<int32_t>(player)) ? R::None : R::NotAllowed;
        default: return handle_command(mode, player, ev, rng);  // garrisons, sell, build, abilities, special weapons, ...
    }
}

cmd::RejectReason TacticalBattle::handle_command(TacticalMode& mode, uint8_t player, const cmd::EventData& ev, SimRng& rng) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
    if (finished_ || !abilities_) return R::NotAllowed;
    const T t = ev.type();
    if (t == T::Garrison || t == T::MoveToGarrison) return s4_command(mode, player, ev, rng);  // S4 garrisons
    // battle host: TacticalBuildEvent (33) / TacticalSell (34) - L1_S4_REMAINING §3.6; b0147: a non-human player's build is
    // never charged (0x42edf0 charge 0: the AI pays at plan accept), a human pays at the build (tactical_build).
    if (t == T::Production) return hg_production_command(mode, player, ev);  // station production, every battle (#660)
    if (t == T::SetupPhaseMove || t == T::SetupPhaseTriggerEnd) return fog_setup_command(mode, player, ev);  // FOWF t05
    if (t == T::TacticalBuild) {
        const uint32_t pw = ev.u("pad"), tw = ev.u("type_index");
        if (pw == cmd::kNoObject || pw > 0x7FFFFFFFu) return R::InvalidTarget;
        const bool ai = player >= galaxy_->players().size() || !galaxy_->players()[player].human;
        return tactical_build(mode, player, static_cast<objects::ObjectId>(pw), static_cast<objects::TypeIndex>(tw), rng, ai);
    }
    if (t == T::TacticalSell) {
        const uint32_t ow = ev.u("object");
        if (ow == cmd::kNoObject || ow > 0x7FFFFFFFu) return R::InvalidUnit;
        return tactical_sell(mode, player, static_cast<objects::ObjectId>(ow));
    }
    // --- OI abilities: RepairHardpointEvent (45, 0x4308b0): adds the event player as a repairer of the hardpoint; no
    // ownership or credit check at command time, no cancel (TACTICAL_GAPS §1.12) ---
    if (t == T::RepairHardpoint) {
        const uint32_t ow = ev.u("object");
        if (ow == cmd::kNoObject || ow > 0x7FFFFFFFu) return R::InvalidUnit;
        return abilities_->repair_hardpoint(static_cast<objects::ObjectId>(ow), ev.u("hardpoint"), static_cast<int32_t>(player))
                   ? R::None
                   : R::InvalidTarget;
    }
    // --- end OI abilities ---
    // S8 t26 (TACTICAL_COMBAT §3.1.1 "Fire-at-position order", command 25 execute 0x40a3b0): readiness >= 0.99, point = the
    // command position when "at position" is set or there is no target object, else the target's bare position; then
    // Fire_Lobbing_At_Position (sw_fire_lobbing_at), then the destroy-after sweep (every live object of the
    // weapon's owner with DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED 0x67, a copy of the owner's list in its order, killed
    // silently) [M: after an accepted order only, as the Lua binding]. [port] Lobbing superweapons of the issuing player
    // only.
    if (t == T::SpecialWeaponFire) {
        const uint32_t ww = ev.u("weapon");
        if (ww == cmd::kNoObject || ww > 0x7FFFFFFFu) return R::InvalidUnit;
        const objects::ObjectStore& store = mode.primary();
        const objects::ObjectHandle wh = store.find(static_cast<objects::ObjectId>(ww));
        if (!store.alive(wh) || store.owner(wh) != static_cast<int32_t>(player)) return R::InvalidUnit;
        const objects::ObjectId wid = store.id(wh);
        static const objects::BehaviorTypeId kDestroyAfter = objects::behavior_type_id("DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED");
        auto destroy_after = [&]() {
            if (kDestroyAfter == objects::kNoBehavior) return;
            const auto owned = store.owned_by(store.owner(wh));
            const std::vector<objects::ObjectHandle> list(owned.begin(), owned.end());
            for (const objects::ObjectHandle h : list)
                if (store.alive(h) && store.has_behavior(h, kDestroyAfter)) bt_kill_silently(mode, h);
        };
        // #460 (0x40a3b0 [H]): a target object for a SPECIAL_WEAPON object or a space station: readiness, the
        // SpecialWeaponsAllowed gate (0x527620), then the fire at the object (0x491cd0, no begin targeting: 0x491b40 is the
        // Lua Fire_Special_Weapon path's) or the station's special-weapon hard point (can-fire test 0x386220 + assign,
        // 0x3822e0). The destroy-after sweep runs whatever the fire returns (0x40a5b2 / 0x40a565 -> 0x40a5b7); a refused
        // fire is InvalidTarget after it.
        if (ev.u("at_position") == 0 && !(combat_ && combat_->fires_at_position(wid))) {
            const uint32_t tw = ev.u("target");
            const objects::ObjectHandle th = tw == cmd::kNoObject || tw > 0x7FFFFFFFu ? objects::ObjectHandle{} : store.find(static_cast<objects::ObjectId>(tw));
            if (!store.alive(th)) return R::InvalidTarget;
            const objects::ObjectId tid = store.id(th);
            const auto swept = [&](bool fired) {  // 0x40a5b7: the sweep, then the fire's outcome
                destroy_after();
                return fired ? R::None : R::InvalidTarget;
            };
            if ((l1_.special_weapons().kinds(wid) & ta::kSwSpecialWeapon) != 0) {
                if (l1_.special_weapons().readiness(wid, frame_) < 1.0f) return R::AbilityNotReady;
                if (!special_weapons_allowed(static_cast<int32_t>(player))) return R::NotAllowed;
                return swept(sw_fire_at_object(mode, wid, tid));
            }
            if (combat_ && combat_->special_weapon_readiness(wid) >= 0.0f) {
                if (combat_->special_weapon_readiness(wid) < 1.0f) return R::AbilityNotReady;
                if (!special_weapons_allowed(static_cast<int32_t>(player))) return R::NotAllowed;
                return swept(combat_->special_weapon_fire(wid, tid));
            }
            return R::Unhandled;
        }
        if (!combat_ || !combat_->fires_at_position(wid)) return R::Unhandled;
        if (l1_.special_weapons().readiness(wid, frame_) < 0.99f) return R::AbilityNotReady;
        Vec3 at{ev.f("x"), ev.f("y"), ev.f("z")};
        if (ev.u("at_position") == 0) {
            const uint32_t tw = ev.u("target");
            const objects::ObjectHandle th = tw == cmd::kNoObject || tw > 0x7FFFFFFFu ? objects::ObjectHandle{} : store.find(static_cast<objects::ObjectId>(tw));
            if (store.alive(th)) at = store.position(th);
        }
        if (!sw_fire_lobbing_at(mode, wid, at)) return R::NotAllowed;
        destroy_after();
        return R::None;
    }
    // cu9g t02 (HUD_GAPS §9.7, command 28 execute 0x5246d0): land only (no bombing-run manager in space). The point is the
    // dequantized wire value (the original's q1..q3 round trip); a valid target starts the run (0x492d60). No RNG.
    // Outcomes: no record / space -> NotAllowed, invalid point -> InvalidPosition (both silent in the original),
    // valid point but the run is not available -> AbilityNotReady (the original logs it and plays the GUI error SFX for
    // the local issuer; the app does that from this reason).
    if (t == T::BombingRun) {
        if (space_ || !l1_.battle_mode()) return R::NotAllowed;
        const bool has_record = l1_.has_bombing_run(static_cast<int32_t>(player));
        if (!has_record) return R::NotAllowed;
        const Vec3 at{ev.f("x"), ev.f("y"), ev.f("z")};
        if (!bombing_run_target_valid(static_cast<int32_t>(player), at)) return R::InvalidPosition;
        if (!bombing_run_available(static_cast<int32_t>(player))) return R::AbilityNotReady;
        return start_bombing_run(mode, static_cast<int32_t>(player), at) ? R::None : R::NotAllowed;
    }
    // #717 (command 54 PlanetaryBombard, execute 0x52aff0 [H]): the human orbital bombardment, land only (no
    // PlanetaryBombardManager in space). The point is the dequantized wire value, |z| < 0.0001 snapped to 0; 0x528a70
    // tests it and 0x528140 starts the strike. Outcomes as BombingRun: no record / space -> NotAllowed, invalid point ->
    // InvalidPosition, not available -> AbilityNotReady (the original logs it and plays the local error SFX); else
    // start_bombardment, which draws the scatter cursor (one RNG draw), as the AI's and Lua's starts do.
    if (t == T::PlanetaryBombard) {
        if (space_ || !l1_.battle_mode()) return R::NotAllowed;
        const int32_t p = static_cast<int32_t>(player);
        if (!l1_.enabled_bombardment(p)) return R::NotAllowed;
        Vec3 at{ev.f("x"), ev.f("y"), ev.f("z")};
        if (std::fabs(at.z) < 0.0001f) at.z = 0.0f;
        if (!bombardment_target_valid(p, at)) return R::InvalidPosition;
        if (!bombardment_available(p)) return R::AbilityNotReady;
        return start_bombardment(mode, p, at, rng) ? R::None : R::NotAllowed;
    }
    // #718 (command 38 TacticalSuperWeapon, execute 0x5d6cd0 [H]): the weapon must be the issuer's and carry the TSW
    // behaviour; op 2 -> 0x42a200, Fire (the planet gate 0x42a720, state 4 with a target -> 5): tsw_fire, the AI's and
    // Lua's path; op 1 -> 0x42a140, a target acquired from state 0 (-> 2). [port] the port's TSW is in state 0 only before
    // its first service (which acquires on its own) and after its release, when 0x42a140 finds no live target dummy
    // either, so op 1 has nothing to do: NotAllowed, as a refused Fire. No RNG.
    if (t == T::TacticalSuperWeapon) {
        const uint32_t ww = ev.u("weapon");
        if (ww == cmd::kNoObject || ww > 0x7FFFFFFFu) return R::InvalidUnit;
        const objects::ObjectStore& store = mode.primary();
        const objects::ObjectHandle wh = store.find(static_cast<objects::ObjectId>(ww));
        if (!store.alive(wh) || store.owner(wh) != static_cast<int32_t>(player)) return R::InvalidUnit;
        const objects::ObjectId wid = store.id(wh);
        if (tsw_state(wid) < 0) return R::InvalidUnit;
        if (ev.u("op") == 2) return tsw_fire(wid) ? R::None : R::NotAllowed;
        return R::NotAllowed;
    }
    if (t != T::SetUnitAbilityMode && t != T::TacticalSpecialAbility && t != T::TacticalSpecialAbilityWithDummyTarget &&
        t != T::SetAbilityAutofire)
        return R::Unhandled;
    const char* list = (t == T::TacticalSpecialAbility || t == T::TacticalSpecialAbilityWithDummyTarget) ? "users" : "units";
    if (!ev.queued()) {
        if (!fleet_state_.orders_empty()) fleet_state_.clear_queues(owned_ids(mode, player, ev.ids(list)));
        return handle_ability(mode, player, ev, rng);
    }
    const std::vector<objects::ObjectId> ids = owned_ids(mode, player, ev.ids(list));
    if (ids.empty()) return R::InvalidUnit;
    const objects::ObjectStore& store = mode.primary();
    QueuedOrder q;
    q.kind = QueuedOrder::Kind::Ability;
    q.player = player;
    if (t == T::TacticalSpecialAbility) {
        const uint32_t w = ev.u("target");
        const objects::ObjectHandle th = w <= 0x7FFFFFFFu ? store.find(static_cast<objects::ObjectId>(w)) : objects::ObjectHandle{};
        if (!store.alive(th)) return R::InvalidTarget;
        q.target = store.id(th);
        const Vec3 p = store.position(th);
        q.x = p.x;
        q.y = p.y;
    } else if (t == T::TacticalSpecialAbilityWithDummyTarget) {
        if (tables_state_.dummy_type < 0) return R::NotAllowed;
        q.x = ev.f("x");
        q.y = ev.f("y");
    }
    q.ability = ev;
    q.ability.set_queued(false);
    const std::vector<objects::ObjectId> now = enqueue(ids, q);
    if (now.empty()) return R::None;
    cmd::EventData run = q.ability;
    std::vector<uint32_t> wire;
    for (const objects::ObjectId id : now) wire.push_back(static_cast<uint32_t>(id));
    run.set_ids(list, std::move(wire));
    return handle_ability(mode, player, run, rng);
}

cmd::RejectReason TacticalBattle::handle_ability(TacticalMode& mode, uint8_t player, const cmd::EventData& ev, SimRng& rng) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
    if (finished_ || !abilities_) return R::NotAllowed;
    objects::ObjectStore& store = mode.primary();
    auto object_of = [&store](uint32_t w) -> tc::ObjectId {
        if (w == cmd::kNoObject || w > 0x7FFFFFFFu) return tc::kNoObject;
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(w));
        return store.alive(h) ? store.id(h) : tc::kNoObject;
    };
    switch (ev.type()) {
        case T::SetUnitAbilityMode: {  // 43
            const auto ids = owned_ids(mode, player, ev.ids("units"));
            if (ids.empty()) return R::InvalidUnit;
            ++stats_.ability_commands;
            const uint32_t n = abilities_->set_unit_ability_mode(ids, static_cast<uint8_t>(ev.u("ability")), ev.u("on") != 0, frame_,
                                                                 object_of(ev.u("object")));
            if (n > 0 && ev.u("play_response") != 0)  // presentation feed (the toggle lines)
                records_.ability_toggles_.push_back({static_cast<int32_t>(player), static_cast<uint8_t>(ev.u("ability")), ev.u("on") != 0});
            return n > 0 ? R::None : R::AbilityNotReady;
        }
        case T::TacticalSpecialAbility: {  // 40
            const auto users = owned_ids(mode, player, ev.ids("users"));
            const tc::ObjectId target = object_of(ev.u("target"));
            if (users.empty()) return R::InvalidUnit;
            if (target == tc::kNoObject) return R::InvalidTarget;
            ++stats_.ability_commands;
            const uint32_t hp = ev.u("id2");  // [port] the hardpoint index field (COMMANDS 2.2: "id32")
            const uint32_t n = abilities_->targeted_ability(users, static_cast<uint8_t>(ev.u("ability")), target,
                                                            hp < 64 ? static_cast<int32_t>(hp) : -1, frame_);
            return n > 0 ? R::None : R::AbilityNotReady;
        }
        case T::TacticalSpecialAbilityWithDummyTarget: {  // 57: Dummy_Barrage_Target at the ground point
            const auto users = owned_ids(mode, player, ev.ids("users"));
            if (users.empty()) return R::InvalidUnit;
            if (tables_state_.dummy_type < 0) return R::NotAllowed;
            const Vec3 at{ev.f("x"), ev.f("y"), ev.f("z")};
            const objects::ObjectId dummy = spawn_dummy_target(mode, static_cast<int32_t>(player), at, rng);  // wave 2b: shared
            // S8 t10 (LOB_SOLVER §3.5 "MARKER removal"): a Remote_Bomb marker has no lifetime - only the toss kills it
            // (MarkerTossed); it stays when the toss never happens. [port] the other abilities' markers keep the expiry.
            // A refused command (no user took the ability) leaves the marker on the normal expiry.
            ++stats_.ability_commands;
            const uint32_t n = abilities_->targeted_ability(users, static_cast<uint8_t>(ev.u("ability")), dummy, -1, frame_);
            if (n > 0 && ev.u("ability") == static_cast<uint32_t>(ta::kPlaceRemoteBomb) && dummy != objects::kNoObjectId && !visuals_.dummies.empty() && visuals_.dummies.back().id == dummy)
                visuals_.dummies.back().frame = 0xFFFFFFFFu;
            return n > 0 ? R::None : R::AbilityNotReady;
        }
        case T::SetAbilityAutofire: {  // 58
            const auto ids = owned_ids(mode, player, ev.ids("units"));
            if (ids.empty()) return R::InvalidUnit;
            ++stats_.ability_commands;
            abilities_->set_autofire(ids, static_cast<uint8_t>(ev.u("ability")), ev.u("on") != 0);
            return R::None;
        }
        default: return R::Unhandled;
    }
}

// --- L1/S4 wave 2b story hook: the command-57 Dummy_Barrage_Target (moved out of handle_command, unchanged) ---
// [port] owned by the issuer's enemy side (attack orders need an enemy target), never auto-targeted, invulnerable;
// not in the spatial trees.
objects::ObjectId TacticalBattle::spawn_dummy_target(TacticalMode& mode, int32_t player, Vec3 at, SimRng& rng) {
    if (tables_state_.dummy_type < 0 || !abilities_) return objects::kNoObjectId;
    objects::ObjectStore& store = mode.primary();
    const int32_t owner = player == req_.info.attacker ? req_.info.defender : req_.info.attacker;
    objects::SpawnParams sp;
    sp.type = static_cast<objects::TypeIndex>(tables_state_.dummy_type);
    sp.owner = owner;
    sp.position = at;
    const objects::ObjectHandle h = store.create(sp);
    tc::UnitSpawn cs;
    cs.id = store.id(h);
    cs.desc = desc_of(static_cast<uint32_t>(tables_state_.dummy_type));
    cs.owner = owner;
    cs.position = tv(at);
    cs.flags = tc::kUnitInvulnerable | tc::kUnitSkipTargeting;
    abilities_->add_unit(cs, cs.desc, frame_, rng);
    visuals_.dummies.push_back({cs.id, h, frame_});
    ++stats_.dummies;
    return cs.id;
}

// --- end L1/S4 wave 2b ---

bool TacticalBattle::change_owner(TacticalMode& mode, objects::ObjectHandle h, int32_t owner) {
    objects::ObjectStore& store = mode.primary();
    if (!store.alive(h) || owner < 0) return false;
    const objects::ObjectId id = store.id(h);
    if (!abilities_ || !abilities_->has_object(id)) return false;
    const int32_t old_owner = store.owner(h);
    if (!store.set_owner(h, owner)) return false;
    mode.trees().set_owner(static_cast<tactical::EntityHandle>(id), owner);
    abilities_->set_owner(id, owner);
    l1_.change_owner(id, owner);  // L1 systems
    if (movement_) movement_->set_owner(id, owner);  // OI tactical: crush hostility
    fog_owner_changed(mode, h, old_owner);  // fog of war: REVEAL vf18 (owner: fog agent)
    s4_owner_changed(mode, id, old_owner, owner);  // S4: garrison owners (STORY_CAPTURE_HERO has no dispatcher: L1_S4_REMAINING §4.3)
    if (Unit* u = unit_by_id(id)) {
        if (owner == req_.info.defender) u->side = 0;
        else if (owner == req_.info.attacker) u->side = 1;
    }
    return true;
}

bool TacticalBattle::script_change_owner(TacticalMode& mode, objects::ObjectHandle h, int32_t owner) {
    objects::ObjectStore& store = mode.primary();
    if (!store.alive(h) || owner < 0) return false;
    if (!owner_change_one(mode, h, owner)) return false;
    team_change_owner(mode, store.id(h), owner);
    return true;
}

bool TacticalBattle::owner_change_one(TacticalMode& mode, objects::ObjectHandle h, int32_t owner) {
    objects::ObjectStore& store = mode.primary();
    if (change_owner(mode, h, owner)) return true;
    const objects::ObjectId id = store.id(h);
    const int32_t old_owner = store.owner(h);
    if (!store.set_owner(h, owner)) return false;
    mode.trees().set_owner(static_cast<tactical::EntityHandle>(id), owner);
    fog_owner_changed(mode, h, old_owner);
    s4_owner_changed(mode, id, old_owner, owner);
    return true;
}

// s78j t04 (TACTICAL_COMBAT §3.5 "Convert and its team rule" step 4, 0x38e5a0): Change_Owner spreads through a team by
// itself - a member calls it on its TEAM container, a container on each member in list order, and an object that already
// has the new owner returns at once. So after `id` (a member or the container) changed, the container follows, then
// every other live member ([port] list order = ascending id, as convert_container's spread in CombatSystem). The
// container's record (Container::owner: loss records, replenish spawns) follows too. CombatSystem::set_owner does not
// spread, so the host does it here for the Lua / story / AI Change_Owner paths.
void TacticalBattle::team_change_owner(TacticalMode& mode, objects::ObjectId id, int32_t owner) {
    objects::ObjectStore& store = mode.primary();
    uint32_t ci = kNoContainer;
    if (const Unit* u = unit_by_id(id)) {
        ci = u->container;
    } else {
        for (size_t c = 0; c < teams_.containers.size(); ++c)
            if (teams_.containers[c].id == id && !teams_.containers[c].removed) ci = static_cast<uint32_t>(c);
    }
    if (ci >= teams_.containers.size()) return;
    Container& ct = teams_.containers[ci];
    ct.owner = owner;
    if (ct.id != id && !ct.removed && store.alive(ct.h) && store.owner(ct.h) != owner) owner_change_one(mode, ct.h, owner);
    for (size_t i = 0; i < units_.size(); ++i) {  // owner_change_one does not add or remove units
        const Unit& m = units_[i];
        if (m.container != ci || m.id == id || !m.alive || m.retreated || !store.alive(m.h) || store.owner(m.h) == owner) continue;
        owner_change_one(mode, m.h, owner);
    }
}

int32_t TacticalBattle::container_owner(objects::ObjectId id) const {
    for (const Container& c : teams_.containers)
        if (c.id == id) return c.owner;
    return -1;
}

bool TacticalBattle::test_attack_idle(objects::ObjectId id, bool arg, SimRng& rng) {
#ifdef ALAMO_SIM_HAVE_ANIM
    if (!hooks_ || !hooks_->world() || !hooks_->world()->contains(id)) return false;
    hooks_->attack_idle(id, arg, frame_, rng);
    return true;
#else
    (void)id, (void)arg, (void)rng;
    return false;
#endif
}

bool TacticalBattle::test_crush(objects::ObjectId crusher, objects::ObjectId victim) {
    if (!unit_by_id(crusher) || !combat_->alive(victim)) return false;
    events_.oi_crush.push_back(mv::CrushEvent{crusher, victim});
    oi_apply_crush(frame_);
    return true;
}

bool TacticalBattle::test_play_clip(objects::ObjectId id, int32_t clip_type) {
#ifdef ALAMO_SIM_HAVE_ANIM
    if (!hooks_ || !hooks_->world() || !hooks_->world()->contains(id)) return false;
    anim::PlayRequest r;
    r.type = clip_type;
    r.index = 0;
    r.loop = true;
    return hooks_->world()->play(id, r, nullptr, hooks_->global_frame()) == anim::PlayResult::Played;
#else
    (void)id, (void)clip_type;
    return false;
#endif
}

// ---- reporting / CRC ----------------------------------------------------------------------------------------------

bool TacticalBattle::unit_attitude(objects::ObjectId id, float& roll_rad, float& pitch_rad) const {
    float r = 0.0f, p = 0.0f;
    bool ok = movement_ && movement_->attitude(id, r, p);
    if (const SpinWreck* w = spin_wreck(id)) {  // #357: a spin-away wreck's simulated roll / pitch
        r = w->roll;
        p = w->pitch;
        ok = true;
    }
    constexpr float kDegToRad = 0.017453292f;  // FIGHTER_FLYING §1.1 k
    roll_rad = r * kDegToRad;
    pitch_rad = p * kDegToRad;
    if (!ok && hit_particle_pitch(id, pitch_rad)) {  // #733: a hit particle turned to its hit normal
        roll_rad = 0.0f;
        return true;
    }
    return ok;
}

bool TacticalBattle::map_placement_pose(objects::ObjectId id, MapPlacementPose& out) const {
    const auto it = std::lower_bound(map_state_.map_poses.begin(), map_state_.map_poses.end(), id, [](const MapPose& e, objects::ObjectId v) { return e.id < v; });
    if (it == map_state_.map_poses.end() || it->id != id) return false;
    out.tilt_x = it->tilt_x;
    out.tilt_y = it->tilt_y;
    out.alt = it->alt;
    out.spawn_health = it->spawn_health;
    return true;
}

std::string TacticalBattle::summary() const {
    auto faction = [this](int32_t p) -> std::string {
        if (p < 0 || static_cast<size_t>(p) >= galaxy_->players().size()) return "-";
        const uint32_t f = galaxy_->players()[static_cast<size_t>(p)].faction;
        return f < galaxy_->rules().factions.size() ? galaxy_->rules().factions[f].name : "?";
    };
    return std::string(space_ ? "space" : "land") + " battle " + req_.map + ": " + std::to_string(stats_.frames) + " frames, " +
           std::to_string(stats_.spawned) + " spawned (" + std::to_string(stats_.reinforcements) + " reinforcements), " +
           std::to_string(stats_.deaths) + " deaths, " + std::to_string(combat_ ? combat_->stats().scans : 0) + " scans, " + std::to_string(stats_.shots) + " shots / " + std::to_string(stats_.hits) +
           " hits, " + std::to_string(stats_.hardpoints_destroyed) + " hardpoints destroyed, " + std::to_string(stats_.activations) +
           " ability activations, " + std::to_string(stats_.particles) + " particle objects, " + std::to_string(stats_.props + stats_.death_clones) +
           " props/clones, winner " + faction(result_.winner) + ", victory " + victory_name(result_.victory) + ", retreated " +
           faction(result_.retreated) + ", galactic losses " + std::to_string(result_.destroyed.size()) +
           (result_.starbase_destroyed ? " + starbase" : "") +
           (skirmish_land() ? ", skirmish base " + std::to_string(stats_.skirmish_prebuilt) + " pre-built of " + std::to_string(stats_.skirmish_pads) +
                                  " pads, " + std::to_string(stats_.pad_builds) + " structures started"
                            : std::string());
}

void TacticalBattle::hash(StateHasher& h) const {
    h.u32(frame_);
    h.boolean(finished_);
    h.i32(retreat_.side);
    h.u32(retreat_.deadline);
    h.boolean(retreat_.complete);
    if (!retreat_.land.empty()) {  // #84: only during a land retreat countdown
        h.u32(static_cast<uint32_t>(retreat_.land.size()));
        for (const objects::ObjectId id : retreat_.land) h.i32(id);
    }
    if (spawners_.used) {  // indigenous spawners and debris pieces (absent until one exists)
        h.u32(static_cast<uint32_t>(spawners_.scanned));
        h.u32(static_cast<uint32_t>(spawners_.sources.size()));
        for (const IndigenousSpawner& s : spawners_.sources) {
            h.i32(s.id);
            h.i32(s.state);
            h.u32(s.next);
            h.u32(static_cast<uint32_t>(s.spawned.size()));
            for (const objects::ObjectId id : s.spawned) h.i32(id);
        }
        h.u32(static_cast<uint32_t>(spawners_.debris.size()));
        for (const DebrisPiece& d : spawners_.debris) {
            h.i32(d.id);
            h.i32(d.particle);
            h.u32(d.expiry);
            h.f32(d.roll);
            h.f32(d.pitch);
            h.f32(d.yaw);
        }
    }
    if (!spawners_.indigenous.empty() || !spawners_.homes.empty()) {  // INDIGENOUS_UNIT objects and their homes
        h.u32(static_cast<uint32_t>(spawners_.indigenous.size()));
        for (const objects::ObjectId id : spawners_.indigenous) h.i32(id);
        h.u32(static_cast<uint32_t>(spawners_.homes.size()));
        for (const IndigenousHome& e : spawners_.homes) {
            h.i32(e.id);
            h.f32(e.home.x);
            h.f32(e.home.y);
            h.f32(e.home.z);
            h.f32(e.leash);
        }
    }
    if (retreat_.flight.state != 0) {  // the retreat jump-out flight (absent while none runs)
        h.u8(retreat_.flight.state);
        h.i32(retreat_.flight.counter);
        h.i32(retreat_.flight.release);
        h.i32(retreat_.flight.sound);
        h.i32(retreat_.flight.wait);
        h.u32(static_cast<uint32_t>(retreat_.flight.list.size()));
        for (const objects::ObjectId id : retreat_.flight.list) h.i32(static_cast<int32_t>(id));
    }
    for (const SkGarrison& g : production_state_.sk_garrisons) {  // a slot's re-delivery once armed (absent before)
        if (g.ids.empty()) {
            h.i32(g.player);
            h.i32(g.timer);
            h.u32(static_cast<uint32_t>(g.pending.size()));
        }
        // tru3 t05 review: the type list a Garrison_Upgrade_Ability changes during play (re-delivered later)
        h.u32(static_cast<uint32_t>(g.types.size()));
        for (const uint32_t t : g.types) h.u32(t);
    }
    if (victory_.cp_armed) {  // the domination timer (absent while not armed)
        h.i32(victory_.cp_timer);
        h.i32(victory_.cp_player);
    }
    if (victory_.declared || victory_.hold != 0 || !victory_.queue.empty()) {  // the victory monitor (absent while idle)
        h.boolean(victory_.declared);
        h.u8(victory_.declaration.type);
        h.i32(victory_.declaration.player);
        h.i32(victory_.countdown);
        h.i32(victory_.hold);
        h.u32(static_cast<uint32_t>(victory_.queue.size()));
        for (const auto& [type, player] : victory_.queue) {
            h.u8(type);
            h.i32(player);
        }
    }
    if (!contained_.empty()) {  // #758: the contained units (absent without any: battles hash as before)
        h.u8(0x46);
        h.u32(static_cast<uint32_t>(contained_.size()));
        for (const ContainedUnit& c : contained_) {
            h.u32(static_cast<uint32_t>(c.galactic));
            h.u32(static_cast<uint32_t>(c.flagship));
            h.i32(c.owner);
            h.u32(c.type);
            h.u8(static_cast<uint8_t>(c.state));
            h.f32(c.at.x);
            h.f32(c.at.y);
            h.f32(c.at.z);
            h.f32(c.face.x);
            h.f32(c.face.y);
            h.f32(c.face.z);
            h.u32(c.participant);
        }
    }
    for (size_t p = 0; p < fleet_state_.cohesion.size(); ++p)  // [port] fleet cohesion: only tight players (none: as before)
        if (fleet_state_.cohesion[p] != 0) {
            h.u8(0x43);
            h.u32(static_cast<uint32_t>(p));
        }
    if (!teams_.attack_blocks.empty()) {  // s78n t20 stage A (absent while none: space and older land states hash as before)
        h.u32(static_cast<uint32_t>(teams_.attack_blocks.size()));
        for (const AttackBlock& r : teams_.attack_blocks) {
            h.i32(r.mover);
            h.i32(r.target);
            h.u8(r.flags);
            h.u32(r.next);
            h.f32(r.gx);
            h.f32(r.gy);
            h.f32(r.ox);  // the last-observed point
            h.f32(r.oy);
            h.f32(r.oz);
            h.u32(r.retry);  // cmb2 t03
            h.i32(r.hp);     // cmb2 t04
        }
    }
    h.u32(deployment_.placed[0]);
    h.u32(deployment_.placed[1]);
    for (uint8_t s = 2; s < side_count(); ++s) h.u32(deployment_.placed[s]);  // only with more than two sides
    h.u32(static_cast<uint32_t>(parts_.size()));
    for (const Participant& p : parts_) {
        h.i32(p.galactic_id);
        h.boolean(p.deployed);
        h.u32(p.spawned);
        h.u32(p.alive);
    }
    h.u32(static_cast<uint32_t>(units_.size()));
    for (const Unit& u : units_) {
        h.i32(u.id);
        h.boolean(u.alive);
        h.boolean(u.retreated);
    }
    h.i32(result_.winner);
    h.u8(result_.victory);
    h.i32(result_.retreated);
    h.boolean(result_.starbase_destroyed);
    h.u32(static_cast<uint32_t>(result_.destroyed.size()));
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    damage_tracking_.hash(h);
#else
    h.u32(0);  // empty DAMAGE_TRACKING store (same layout without engine/ai)
#endif
    if (fleet_state_.queue_used) hash_queues(h);  // [port: Gabriel] order queues (absent until an order was queued)
    if (fleet_state_.groups.used()) fleet_state_.groups.hash(h);  // [port] fleet groups (absent until a group was made; never with the switch off)
    s4_hash(h);                       // S4: garrisons / capture points (absent while none exist)
    if (bt_.used) bt_hash(h);         // battle host: pad units, HIJACK reserves, lead object, attrition (absent until used)
    if (!fighters_.records.empty()) {      // fighter formations (absent while none)
        h.u32(static_cast<uint32_t>(fighters_.records.size()));
        for (const FighterFormationRecord& r : fighters_.records) {
            h.i32(r.key);
            h.u8(r.flags);
            h.f32(r.goal.x);
            h.f32(r.goal.y);
            h.f32(r.goal.z);
            h.i32(r.goal_object);  // the auto blocks are hashed with the movement formation
        }
    }
    if (!land_formations_.records.empty()) {  // land formation records (absent while none: space and older land states as before)
        h.u8(0x4C);
        h.u32(static_cast<uint32_t>(land_formations_.records.size()));
        for (const LandFormationRecord& r : land_formations_.records) {
            h.i32(r.mover);
            h.u8(r.flags());  // #488: the same bytes as before the stack (blocks[0] and the auto block on top)
            h.f32(r.goal().x);
            h.f32(r.goal().y);
            h.f32(r.goal().z);
            h.i32(r.goal_object());
            h.i32(r.pushed());
            h.u32(r.next);
            h.f32(r.seen.x);
            h.f32(r.seen.y);
            h.f32(r.seen.z);
            if (r.wait) {  // #510: a state-6 wait (absent otherwise: the bytes as before)
                h.u8(6);
                h.u32(r.deadline);
            }
            // #489: a stack holding queued waypoints (0x08) adds every block (absent otherwise: the bytes as before)
            if (std::any_of(r.blocks.begin(), r.blocks.end(), [](const mv::FighterBlock& b) { return (b.flags & mv::kMoveFlagQueue) != 0; })) {
                h.u32(static_cast<uint32_t>(r.blocks.size()));
                for (const mv::FighterBlock& b : r.blocks) {
                    h.u8(b.kind);
                    h.i32(b.object);
                    h.i32(b.hard_point);
                    h.f32(b.point.x);
                    h.f32(b.point.y);
                    h.f32(b.facing);
                    h.f32(b.threat);
                    h.u8(b.flags);
                    h.u8(static_cast<uint8_t>((b.pushed ? 1 : 0) | (b.own_speed ? 2 : 0) | (b.loop ? 4 : 0)));
                }
            }
        }
    }
    if (!clash_.manager.empty()) clash_.manager.hash(h);  // running hero clashes (absent while none)
    if (!deployment_.landings.empty()) {         // landing objects waiting for take-off (absent while none)
        h.u32(static_cast<uint32_t>(deployment_.landings.size()));
        for (const Landing& l : deployment_.landings) {
            h.i32(l.id);
            h.u8(l.state);
            h.u32(l.unloaded);
            h.u32(l.timer_start + l.timer_len);
            h.u32(l.remove_frame);
            h.u32(l.anim_start);  // the Land / Takeoff clip that gates states 1 and 3
            h.u32(l.anim_count);
            h.f32(l.anim_rate);
        }
    }
}

void TacticalBattle::hash_abilities(StateHasher& h) const {
    if (abilities_) abilities_->hash(h);
    if (combat_) combat_->hash_extended(h);
    if (movement_) movement_->hash_speed(h);
    h.u32(static_cast<uint32_t>(units_.size()));
    for (const Unit& u : units_) {
        h.u8(u.side);
        h.boolean(u.engines_offline);
    }
    h.u32(static_cast<uint32_t>(teams_.containers.size()));
    for (const Container& c : teams_.containers) {
        h.i32(c.id);
        h.u32(c.alive);
    }
    h.u32(static_cast<uint32_t>(visuals_.particles.size()));
    for (const TimedObject& p : visuals_.particles) {
        h.i32(p.id);
        h.u32(p.frame);
    }
    if (!visuals_.hit_particles.empty()) {  // #733 (absent while none)
        h.u32(static_cast<uint32_t>(visuals_.hit_particles.size()));
        for (const HitParticle& r : visuals_.hit_particles) {
            h.i32(r.id);
            h.i32(r.host);
        }
    }
    h.u32(static_cast<uint32_t>(visuals_.dummies.size()));
    for (const TimedObject& d : visuals_.dummies) {
        h.i32(d.id);
        h.u32(d.frame);
    }
    if (!visuals_.death_clones.empty()) {  // refixf t04 (absent while none)
        h.u32(static_cast<uint32_t>(visuals_.death_clones.size()));
        for (const TimedObject& c : visuals_.death_clones) {
            h.i32(c.id);
            h.u32(c.frame);
        }
    }
    if (!visuals_.spin_wrecks.empty()) spin_hash(h);  // #357 (absent while none)
    if (!visuals_.structure_turrets.empty()) structure_turret_hash(h);  // #1205 (absent while none)
    if (l1_.used) l1_hash(h);  // L1 systems (absent until a pack / jump / engine entry existed)
    if (pads_.used) pads_hash(h);  // Int-final: build pads (absent until a pad was used)
    if (!events_.oi_respawns.empty()) oi_hash(h);  // OI abilities: pending Tactical_Respawn creations (absent while none)
    if (hg_.used) hg_hash(h);  // hangars: carriers, launches, upgrade tech (absent until a carrier / upgrade existed)
}
}  // namespace alamo::sim
