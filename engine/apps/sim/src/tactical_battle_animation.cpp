#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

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

}  // namespace alamo::sim
