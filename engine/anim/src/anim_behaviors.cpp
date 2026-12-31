#include "alamo/anim/anim_behaviors.hpp"
#include "alamo/core/frames.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"

namespace alamo::anim {

uint64_t seconds_to_frames(float seconds) {
    if (!(seconds > 0.0f)) return 0;
    // x86 truncation (alamo/core/frames.hpp); out of int32 range 0x80000000 frames, read unsigned.
    return static_cast<uint32_t>(frames_trunc(seconds * static_cast<float>(kSimTicksPerSecond)));
}

int32_t flinch_type(float fx, float fy, float dx, float dy, bool attacking) {
    // cos^2 45 deg = 0.5: compare 2 dot^2 with |f|^2 |d|^2 (no trig, no sqrt).
    const float dot = fx * dx + fy * dy;
    const float cross = fx * dy - fy * dx;
    const float lf = fx * fx + fy * fy, ld = dx * dx + dy * dy;
    int32_t base = kAnimFlinchFront;
    if (lf > 0.0f && ld > 0.0f) {
        const bool steep = 2.0f * dot * dot > lf * ld;
        if (steep && dot > 0.0f) base = kAnimFlinchBack;        // travelling along the facing: hit from behind
        else if (steep && dot < 0.0f) base = kAnimFlinchFront;  // travelling against the facing: from the front
        else base = cross > 0.0f ? kAnimFlinchRight : kAnimFlinchLeft;
    }
    return attacking ? base + (kAnimAttackFlinchLeft - kAnimFlinchLeft) : base;
}

float Corpse::alpha(uint64_t frame) const {
    if (phase != CorpsePhase::Fading) return 1.0f;
    if (fade_frames == 0 || frame >= phase_end) return 0.0f;
    return static_cast<float>(phase_end - frame) / static_cast<float>(fade_frames);
}

// ---- state lookup ------------------------------------------------------------------------------------

AnimBehaviors::Entry* AnimBehaviors::find(ObjectId id) {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), id, [](const Entry& e, ObjectId v) { return e.id < v; });
    return (it != entries_.end() && it->id == id) ? &*it : nullptr;
}

const AnimBehaviors::Entry* AnimBehaviors::find(ObjectId id) const {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), id, [](const Entry& e, ObjectId v) { return e.id < v; });
    return (it != entries_.end() && it->id == id) ? &*it : nullptr;
}

AnimBehaviors::Entry& AnimBehaviors::entry(ObjectId id) {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), id, [](const Entry& e, ObjectId v) { return e.id < v; });
    if (it != entries_.end() && it->id == id) return *it;
    Entry e;
    e.id = id;
    return *entries_.insert(it, e);
}

Corpse* AnimBehaviors::find_corpse(ObjectId id) {
    const auto it = std::lower_bound(corpses_.begin(), corpses_.end(), id, [](const Corpse& c, ObjectId v) { return c.id < v; });
    return (it != corpses_.end() && it->id == id) ? &*it : nullptr;
}

const Corpse* AnimBehaviors::corpse(ObjectId id) const {
    const auto it = std::lower_bound(corpses_.begin(), corpses_.end(), id, [](const Corpse& c, ObjectId v) { return c.id < v; });
    return (it != corpses_.end() && it->id == id) ? &*it : nullptr;
}

bool AnimBehaviors::is_corpse(ObjectId id) const { return corpse(id) != nullptr; }

void AnimBehaviors::detach(ObjectId id) {
    if (Corpse* c = find_corpse(id)) c->detached = true;
}

void AnimBehaviors::hold_spin(ObjectId id) {
    if (Corpse* c = find_corpse(id); c && c->phase == CorpsePhase::SpinAway) c->phase_end = kNeverFrames;
}

bool AnimBehaviors::held_spin(ObjectId id) const {
    const Corpse* c = corpse(id);
    return c && c->phase == CorpsePhase::SpinAway && c->phase_end == kNeverFrames;
}

void AnimBehaviors::remove(ObjectId id) {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [id](const Entry& e) { return e.id == id; }), entries_.end());
    corpses_.erase(std::remove_if(corpses_.begin(), corpses_.end(), [id](const Corpse& c) { return c.id == id; }), corpses_.end());
}

// ---- flinch ------------------------------------------------------------------------------------------

float explosion_flinch_weight(float intensity, float range, Float3 offset) {
    const float d2 = offset.x * offset.x + offset.y * offset.y;  // d^2_xy
    return std::clamp(intensity * (1.0f - 0.5f * d2 / (range * range)), 0.25f, 1.0f);
}

bool AnimBehaviors::on_hit(AnimWorld& w, ObjectId id, const FlinchParams& p, float fx, float fy, float dx, float dy, SimRng& rng,
                           uint64_t frame, float weight) {
    // 0x62dde0 (s78l t03 step-2 bookkeeping "Start" [H]): the cooldown timer ready, I +0x58 = 0, not a Deploys type, the
    // current clip A attack-like / Attack Idle / idle-class.
    if (is_corpse(id) || !w.contains(id) || p.deploys) return false;
    const Entry* old = find(id);
    if (old && (old->flinch_weight != 0.0f || frame < old->timer_start + old->timer_frames)) return false;
    const AnimModel* m = w.model(id);
    if (!m) return false;
    const int32_t cur = w.current_type(id);
    const bool attacking = is_attack_like(cur) || cur == kAnimAttackIdle;
    if (!(is_idle_like(cur) || attacking)) return false;  // no clip, moving, turning, dying: no flinch
    const int32_t type = flinch_type(fx, fy, dx, dy, attacking);
    if (m->variant_count(type) == 0) return false;  // no clip: nothing (no draw)
    PlayRequest r;
    r.type = type;
    r.index = kRandomVariant;  // synced
    r.loop = true;
    r.blend_seconds = p.blend_seconds;
    r.blend_mode = 2;
    r.speed = 1.0f;
    if (w.play(id, r, &rng, frame) != PlayResult::Played) return false;
    Entry& e = entry(id);
    e.flinch_weight = weight;
    e.flinch_prev = cur;
    return true;
}

bool AnimBehaviors::flinch_step(AnimWorld& w, Entry& e, const FlinchParams& p, SimRng& rng, uint64_t frame) {
    // s78l t03 "Service step 2" [H unless tagged], while I +0x5c is set.
    if (e.flinch_prev == kNoAnimType || !w.contains(e.id)) return false;
    const bool fading = w.crossfading(e.id);
    if (w.current_type(e.id) != e.flinch_prev) {  // still on the flinch (or on a clip that replaced it)
        if (e.flinch_weight > 0.0f) {
            if (!fading) {  // the fade has ended: the hold, FPS x Max_Flinch_Hold_Seconds x I +0x58
                const float hold = static_cast<float>(kSimTicksPerSecond) * p.hold_seconds * e.flinch_weight;
                e.timer_start = frame;
                e.timer_frames = hold > 0.0f ? static_cast<uint32_t>(frames_trunc(hold)) : 0u;
                e.flinch_weight = 0.0f;
            }
        } else if (frame >= e.timer_start + e.timer_frames) {  // the hold is over: replay the interrupted clip
            PlayRequest r;
            r.type = e.flinch_prev;
            r.index = kRandomVariant;  // synced when >= 2 variants
            r.loop = false;
            r.blend_seconds = p.blend_seconds;
            r.blend_mode = 3;
            r.speed = 1.0f;  // [port]
            w.play(e.id, r, &rng, frame);
        }
        return true;
    }
    if (fading) return true;  // back on the old clip, still fading in
    const bool attack = is_attack_like(e.flinch_prev) || e.flinch_prev == kAnimAttackIdle;
    e.timer_start = frame;
    e.timer_frames = seconds_to_frames(attack ? p.attack_interval_seconds : p.idle_interval_seconds);
    e.flinch_prev = kNoAnimType;
    return false;
}

bool AnimBehaviors::flinching(ObjectId id) const {
    const Entry* e = find(id);
    return e && e->flinch_prev != kNoAnimType;
}

uint64_t AnimBehaviors::next_flinch_frame(ObjectId id) const {
    const Entry* e = find(id);
    return e ? e->timer_start + e->timer_frames : 0;
}

int32_t AnimBehaviors::flinch_interrupted(ObjectId id) const {
    const Entry* e = find(id);
    return e ? e->flinch_prev : kNoAnimType;
}

float AnimBehaviors::flinch_weight(ObjectId id) const {
    const Entry* e = find(id);
    return e ? e->flinch_weight : 0.0f;
}

// ---- idle --------------------------------------------------------------------------------------------

int32_t presence_idle_type(const AnimModel* m, ObjectId id, const IdleParams& idle, std::span<const IdleRecord> records,
                           bool clip_fallback) {
    if (!idle.presence || !*idle.presence || records.empty()) return idle.idle_type;
    const int32_t t = (*idle.presence)(id, records);
    if (t == kNoAnimType) return idle.idle_type;
    if (clip_fallback && m && m->variant_count(t) == 0) return idle.idle_type;  // no clip: the plain idle (header)
    return t;
}

std::span<const IdleRecord> AnimBehaviors::idle_records(ObjectId id) const {
    const Entry* e = find(id);
    return e ? std::span<const IdleRecord>(e->records) : std::span<const IdleRecord>{};
}

void AnimBehaviors::presence_refresh(ObjectId id, ObjectId presence, int32_t frames) {
    if (is_corpse(id)) return;
    std::vector<IdleRecord>& v = entry(id).records;
    const auto it = std::lower_bound(v.begin(), v.end(), presence, [](const IdleRecord& r, ObjectId p) { return r.presence < p; });
    if (it != v.end() && it->presence == presence) it->frames = frames;
    else v.insert(it, IdleRecord{presence, frames});
}

void AnimBehaviors::idle_gated(ObjectId id) {
    if (Entry* e = find(id)) {
        e->records.clear();
        e->flinch_weight = 0.0f;  // s78l t03 (a): I +0x58 := 0
    }
}

bool AnimBehaviors::yaw_changed(ObjectId id, float yaw_deg) const {
    const Entry* e = find(id);
    if (!e || !e->have_yaw) return false;
    float d = yaw_deg - e->last_yaw;
    while (d > 180.0f) d -= 360.0f;
    while (d <= -180.0f) d += 360.0f;
    return d > 0.01f || d < -0.01f;
}

bool AnimBehaviors::service_idle(AnimWorld& w, ObjectId id, const IdleParams& idle_in, IdleTarget target, SimRng& rng, uint64_t frame) {
    // IdleBehavior service 0x62e570 from step 3 (the moving / deploying early returns are the caller's).
    if (is_corpse(id) || !w.contains(id)) return false;
    // Step 2 (#361): the flinch bookkeeping, before the TARGETING lookup.
    Entry* fe = find(id);
    const bool flinch_busy = fe && flinch_step(w, *fe, idle_in.flinch, rng, frame);
    const SlotView cur = w.slot(id);
    const AnimModel* m = w.model(id);
    const bool from_attack = cur.clip && (is_attack_like(cur.type) || cur.type == kAnimAttack || cur.type == kAnimAttackIdle);
    const bool finished = cur.clip && cur.mode == SlotMode::Finished;
    PlayRequest r;
    r.type = kAnimAttackIdle;
    r.index = 0;
    r.loop = false;
    r.blend_seconds = 0.0f;
    r.speed = 1.0f;
    if (target == IdleTarget::Target) {
        // Step 4: one synced draw on every service, countdown = r + 90; Attack Idle again only after a finished
        // attack-like / Attack / Attack Idle clip (no draw for that play). Nothing else.
        Entry& e = entry(id);
        e.idle_countdown = kEngagedBaseFrames + static_cast<uint64_t>(rng.range_int(0, kEngagedRandomFrames));
        e.records.clear();  // the record list goes with a target
        if (from_attack && finished && m && m->variant_count(kAnimAttackIdle) > 0) return w.play(id, r, nullptr, frame) == PlayResult::Played;
        return false;
    }
    // Step 5: no target. The records and the countdown age; nothing more during a flinch or while the clip plays.
    Entry* e = find(id);
    if (e) {
        size_t keep = 0;  // every value - 1, a record below 1 erased (order kept)
        for (IdleRecord& rec : e->records) {
            if (--rec.frames >= 1) e->records[keep++] = rec;
        }
        e->records.resize(keep);
    }
    if (e && e->idle_countdown > 0) --e->idle_countdown;
    // The default idle type (0x395920) is read after the aging. #364 (§A.11 [M]): a type without clips is kept (its play
    // fails, so the unit holds its last frame).
    IdleParams idle = idle_in;
    idle.idle_type =
        presence_idle_type(m, id, idle_in, e ? std::span<const IdleRecord>(e->records) : std::span<const IdleRecord>{}, false);
    if (flinch_busy) return false;
    // #363 (0x62e570 step 5 [H]): T = the default idle (0x395920), C = the current primary clip type (0x3956a0); restart when
    // T != C and their crouch classes (0x27b570: 67, 71, 72, 73) differ. Computed every service, no stored value; a clip whose
    // mode is neither finished nor none is kept unless restart. The targeted branch below takes it as retail does.
    const bool restart = cur.clip && idle.idle_type != cur.type && is_crouch(idle.idle_type) != is_crouch(cur.type);
    if (cur.clip && !finished && !restart) return false;
    if (from_attack && target != IdleTarget::None) {
        if (e && e->idle_countdown > 0) {
            r.blend_seconds = rng.range_float(0.2f, 0.75f);  // drawn even without the clip [M]
            return w.play(id, r, nullptr, frame) == PlayResult::Played;
        }
        r.type = idle.idle_type;  // the default idle, idle blend
        r.blend_seconds = w.tunables().idle_blend_seconds;
        return w.play(id, r, nullptr, frame) == PlayResult::Played;
    }
    return w.service_idle(id, idle.idle_type, restart, rng, frame);
}

uint64_t AnimBehaviors::idle_countdown(ObjectId id) const {
    const Entry* e = find(id);
    return e ? e->idle_countdown : 0;
}

// ---- locomotor / deploy ------------------------------------------------------------------------------

bool is_move_family(int32_t t) {
    return t == kAnimMove || t == kAnimFireMove || t == kAnimWalkMove || t == kAnimCrouchMove || t == kAnimDeployedWalk;
}

bool is_walk_transition_clip(int32_t t) { return t >= 16 && t <= 20; }

float infantry_turn_blend(float err_deg, float rate_deg_per_frame, float cap) {
    // ledger: consumes GameConstants.InfantryTurnBlendTime (the cap: AnimTunables::infantry_turn_blend_seconds)
    if (!(rate_deg_per_frame > 0.0f)) return cap;
    float d = err_deg;  // 0x20b100: into [0, 360)
    if (d >= 360.0f) d -= 360.0f;
    else if (d < 0.0f) d += 360.0f;
    const float t = (std::fabs(d) / rate_deg_per_frame) * 0.03333f;
    return cap <= t ? cap : t;
}

int32_t default_idle_type(const AnimModel* m, const LocomotorInput& in, const IdleParams& idle, bool clip_fallback) {
    // 0x395920: Idle Crouch when crouched, else the container's mapping when garrisoned, else the idle. [port] for the
    // stop clip, a type without clips falls back to the plain idle; #364: the IDLE service keeps it (clip_fallback false).
    int32_t t = in.crouched ? kAnimIdleCrouch : (in.idle_type != kNoAnimType ? in.idle_type : idle.idle_type);
    if (clip_fallback && m && m->variant_count(t) == 0) t = idle.idle_type;
    return t;
}

uint32_t AnimBehaviors::service_locomotor(AnimWorld& w, ObjectId id, const LocomotorParams& p, const LocomotorInput& in, SimRng& rng,
                                          uint64_t frame) {
    if (is_corpse(id) || !w.contains(id)) return 0;
    const AnimModel* m = w.model(id);
    if (!m) return 0;
    Entry& e = entry(id);
    float dyaw = 0.0f;
    if (e.have_yaw) {
        dyaw = in.yaw_deg - e.last_yaw;
        while (dyaw > 180.0f) dyaw -= 360.0f;
        while (dyaw <= -180.0f) dyaw += 360.0f;
    }
    e.last_yaw = in.yaw_deg;
    e.have_yaw = true;
    e.last_crouch = in.crouched;
    const AnimTunables& tn = w.tunables();
    const float move_blend = tn.move_blend_seconds, idle_blend = tn.idle_blend_seconds;
    const int32_t cur = w.current_type(id);
    // mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §B4 "Blend times" [H]): a team member's blend into `next` (0x62c420): from an idle-
    // or turn-like clip TeamMoveBlendTime (TeamCrouchMoveBlendTime into a crouch clip); else into an idle-like clip
    // IdleWalkBlendTime (CrouchIdleWalkBlendTime into a crouch idle); else 0.2 s, 0.4 s when the CROUCHMOVE state changes.
    const auto team_blend = [&](int32_t next) -> float {
        if (is_idle_like(cur) || is_turn(cur)) return is_crouch(next) ? tn.team_crouch_move_blend_seconds : tn.team_move_blend_seconds;
        if (is_idle_like(next)) return is_crouch(next) ? tn.crouch_idle_walk_blend_seconds : tn.idle_walk_blend_seconds;
        return (cur == kAnimCrouchMove) == (next == kAnimCrouchMove) ? kTeamClipSwitchBlendSeconds : kTeamCrouchSwitchBlendSeconds;
    };
    const bool moving = in.movable && in.speed > 0.0f;
    IdleParams ip = p.idle;
    ip.idle_type = default_idle_type(m, in, p.idle);
    // the presence step comes after the crouch test and the garrison override (0x395920).
    if (in.crouched || in.idle_type != kNoAnimType) ip.presence = nullptr;
    IdleParams service_ip = ip;  // #364: the IDLE service's default idle keeps a type without clips
    service_ip.idle_type = default_idle_type(m, in, p.idle, false);
    // the IDLE service (0x62e570) after the locomotor's play, every call for an object with IDLE
    // unless the moving gate stops it (step 1: the locomotor has a path - in.on_path - and no Allow_Idle_When_Moving;
    // then the records are cleared). Plays started: the locomotor's + the idle's. A crouch change restarts the idle through
    // the service's crouch-class test (#363).
    const auto then_idle = [&](uint32_t plays) -> uint32_t {
        if (!in.has_idle) return plays;
        if (in.movable && in.on_path && !in.allow_idle_when_moving) {
            idle_gated(id);
            return plays;
        }
        return plays + (service_idle(w, id, service_ip, in.target, rng, frame) ? 1u : 0u);
    };
    // bkx1 t04 (BKX1_RENDER_RE §2.1 / §2.2 [H]): the Walk_Transition clips follow the locomotor. MOVESTART (16, state
    // 0x12) and the end clip (17..20, state 0x14) start when the locomotor starts them: variant 0 ([port] no variant draw,
    // vanilla ships only _00), one-shot, at the locomotor's frame and rate; MOVESTART blends in over the move blend ([port]
    // retail's blend global 0x140b39904 is unread), an end clip is a hard cut. A missing clip changes nothing (§2.3: the
    // current clip stays). anm1 t01 (BKR2 Q2 (c) [H]): with no end clip the locomotor plays the idle the same way.
    if (is_walk_transition_clip(in.wt_clip) || in.wt_clip == kAnimIdle) {
        if (cur == in.wt_clip) {
            w.set_speed(id, in.wt_rate);
            return then_idle(0);
        }
        if (m->variant_count(in.wt_clip) == 0) return then_idle(0);
        PlayRequest r;
        r.type = in.wt_clip;
        r.index = 0;
        r.loop = false;
        r.blend_seconds = in.wt_clip == 16 ? move_blend : 0.0f;
        r.speed = in.wt_rate;
        r.start_frame = in.wt_pos;
        return then_idle(w.play(id, r, nullptr, frame) == PlayResult::Played ? 1u : 0u);
    }
    if (moving) {
        const float ratio = in.max_speed > 0.0f ? in.speed / in.max_speed : 1.0f;
        int32_t want = kAnimMove;
        if (in.deployed) want = kAnimDeployedWalk;
        else if (in.crouched) want = kAnimCrouchMove;
        else if (in.burning) want = kAnimFireMove;
        else if (m->variant_count(kAnimWalkMove) > 0 && ratio < p.walk_speed_ratio) want = kAnimWalkMove;
        if (m->variant_count(want) == 0) want = kAnimMove;
        if (m->variant_count(want) == 0) return then_idle(0);
        float base = want == kAnimDeployedWalk ? p.deployed_walk_anim_speed : p.movement_anim_speed;
        if (want == kAnimWalkMove) base = p.scaled_walk_speed == 0.0f ? 1.0f : in.max_speed / p.scaled_walk_speed;  // FoC 0x374bd0
        // Walkers clamp the walk ratio at 0x61fa5d. Team infantry multiply by the raw ratio at 0x62c637.
        const bool infantry_walk = want == kAnimWalkMove && in.team_member;
        float speed = base * (infantry_walk ? ratio : std::max(ratio, p.min_move_ratio));
        // bkx1 t04 (MOVEMENT §3.5.2 C.1, BKX1_RENDER_RE §2.1): a Walk_Transition unit's MOVE clip is the locomotor's tracked
        // clip, at its rate f x V / S, so the end clip it picks from that phase starts from the pose on screen.
        if (want == kAnimMove && in.wt_clip == kAnimMove) speed = in.wt_rate;
        if (cur == want) {
            w.set_speed(id, speed);
            return then_idle(0);
        }
        // mcx4 t11 (0x61f840 [H]): the walker's move clips blend MoveBlendTime, except a Walk_Transition unit's (its MOVE
        // continues the MOVESTART pose) and Deployed_Walk (pack +0x2b3): blend 0; a team member's: team_blend.
        const bool cut = in.wt_clip == kAnimMove || want == kAnimDeployedWalk;
        const float blend = in.team_member ? team_blend(want) : (cut ? 0.0f : move_blend);
        if (is_move_family(cur)) {
            w.switch_preserving_phase(id, want, 0, true, blend, speed, frame);
            return then_idle(1);
        }
        PlayRequest r;
        r.type = want;
        r.index = 0;
        r.loop = true;
        r.blend_seconds = blend;
        r.speed = speed;
        const ClipRef* c = m->clip(want, 0);
        const uint32_t count = c && c->clip ? c->clip->frame_count : 0u;
        // bkx1 t04 (§2.1, state 0x13 [H]): MOVE after MOVESTART starts at the locomotor's carry-over frame int(+0xf4), no draw
        if (in.wt_clip == kAnimMove && is_walk_transition_clip(cur)) r.start_frame = in.wt_pos;
        else if (count > 0) r.start_frame = static_cast<float>(rng.range_int(0, static_cast<int32_t>(count) - 1));  // synced
        w.play(id, r, &rng, frame);
        return then_idle(1);
    }
    if (in.movable && !in.host_turn && (dyaw > 0.01f || dyaw < -0.01f)) {
        // Turning in place: TURNL for a counter-clockwise (positive) yaw change [port sign].
        const int32_t turn = dyaw > 0.0f ? (in.crouched ? kAnimTurnLeftCrouch : kAnimTurnLeft) : (in.crouched ? kAnimTurnRightCrouch : kAnimTurnRight);
        const bool interruptible = cur == kNoAnimType || is_idle_like(cur) || is_turn(cur) || w.current_mode(id) == SlotMode::Finished;
        if (m->variant_count(turn) > 0 && interruptible && (cur != turn || w.current_mode(id) == SlotMode::Finished)) {
            PlayRequest r;
            r.type = turn;
            r.index = 0;
            r.loop = false;
            // mcx4 t11 (0x620190 / 0x62bef0 [H]): min(time to turn, InfantryTurnBlendTime)
            r.blend_seconds = infantry_turn_blend(in.turn_error_deg, in.turn_rate_deg, tn.infantry_turn_blend_seconds);
            r.speed = 1.0f;
            return then_idle(w.play(id, r, &rng, frame) == PlayResult::Played ? 1u : 0u);
        }
    }
    if (is_move_family(cur) || is_walk_transition_clip(cur)) {  // also after an end clip (0x15 -> the idle, §2.2)
        PlayRequest r;  // stopped: back to the idle (then the idle behaviour); the records before this frame's aging
        r.type = presence_idle_type(m, id, ip, e.records);
        r.loop = p.idle.loop_idle;
        // mcx4 t11 (0x61f510 / 0x62c420 [H]): from a move clip the walker's idle blends IdleWalkBlendTime, a team member's
        // team_blend; after a Walk_Transition end clip (state 0x15, 0x61fc30) the .bss global 0x140b39908 ([port] the idle
        // blend). [port M] the idle starts when the speed reaches 0, not the retail lead time before arrival.
        r.blend_seconds = in.team_member ? team_blend(r.type) : (is_move_family(cur) ? tn.idle_walk_blend_seconds : idle_blend);
        r.speed = p.idle.idle_rate;
        w.play(id, r, &rng, frame);
        return then_idle(1);
    }
    return then_idle(0);
}

bool AnimBehaviors::deploy(AnimWorld& w, ObjectId id, bool undeploy, float rate, SimRng& rng, uint64_t frame) {
    if (is_corpse(id) || !w.contains(id)) return false;
    PlayRequest r;
    r.type = undeploy ? kAnimUndeploy : kAnimDeploy;
    r.index = kRandomVariant;
    r.loop = false;
    r.blend_seconds = kDeployBlendSeconds;
    r.speed = rate;
    return w.play(id, r, &rng, frame) == PlayResult::Played;
}

bool AnimBehaviors::deploy_at_end(AnimWorld& w, ObjectId id, uint64_t frame) {
    if (is_corpse(id) || !w.contains(id)) return false;
    const AnimModel* m = w.model(id);
    const ClipRef* c = m ? m->clip(kAnimDeploy, 0) : nullptr;
    if (!c || !c->clip) return false;
    PlayRequest r;
    r.type = kAnimDeploy;
    r.index = 0;
    r.loop = false;
    r.blend_seconds = 0.2f;
    r.speed = 1.0f;
    r.start_frame = c->clip->frame_count > 0 ? static_cast<float>(c->clip->frame_count - 1) : 0.0f;
    return w.play(id, r, nullptr, frame) == PlayResult::Played;
}

// ---- death / corpse ----------------------------------------------------------------------------------

uint64_t one_shot_frames(uint32_t frame_count, float fps, float speed) {
    // AnimWorld::advance_row of a one-shot slot started at frame 0: frame += fps x dt x speed per sim frame, finished once
    // it reaches max(count - 2, 0). [port] dt = float(1 / 30) every frame (the world's dt is float(t - last) of double
    // times, equal to it but for a rounding at large t; the sim schedule does not depend on the world).
    if (frame_count <= 2) return 0;  // last frame 0: finished by the (dt = 0) advance of the start frame itself
    const float dt = static_cast<float>(1.0 / kSimTicksPerSecond);
    const float step = fps * dt * speed;
    float f = 0.0f;
    // limit: guard one-shot finish search bound (~6 days of sim time = never)
    constexpr uint64_t kCap = 1ull << 24;  // ~6 days of sim time: treated as never
    for (uint64_t n = 1; n <= kCap; ++n) {
        bool finished = false;
        f = advance_one_shot(f, step, frame_count, finished);
        if (finished) return n;
        if (!(step > 0.0f)) break;
    }
    return kNeverFrames;
}

DeathPlan plan_death(const AnimModel* m, const DeathParams& p, uint8_t damage_kind, SimRng& rng) {
    DeathPlan d;
    if (p.spin_decision) {
        d.spin = *p.spin_decision;  // #356: the caller's draw (combat's DeathBehavior Initialise decision)
    } else if (p.spin_away) {
        // #357 (DeathBehavior Initialise 0x58cdb0 [H]): with Spin_Away_On_Death always one synced Get_Float(0, 1), spinning when
        // the draw <= Spin_Away_On_Death_Chance (+0x2208, default 0) - the rule of combat's draw (#356).
        d.spin = rng.range_float(0.0f, 1.0f) <= p.spin_away_chance;
    }
    if (d.spin) {
        d.lifetime = seconds_to_frames(p.spin_away_seconds);
        return d;
    }
    (void)damage_kind;  // the kind never picks the death clip (DeathBehavior 0x58cdb0 plays +0xd98 / +0xd9c)
    const int32_t type = p.type;
    uint32_t index = p.index;
    const uint32_t count = m ? m->variant_count(type) : 0u;
    if (index == kRandomVariant) index = count > 0 ? static_cast<uint32_t>(rng.range_int(0, static_cast<int32_t>(count) - 1)) : 0u;
    const ClipRef* c = m ? m->clip(type, index) : nullptr;
    uint64_t clip_frames = 0;
    if (c && c->clip) {
        d.type = type;
        d.variant = index;
        clip_frames = one_shot_frames(c->clip->frame_count, c->clip->fps, 1.0f);
    } else if (p.remove_upon_death) {
        d.remove_now = true;
        return d;
    }
    if (p.persistence_seconds < 0.0f || clip_frames == kNeverFrames) {
        d.forever = true;
        return d;
    }
    d.lifetime = (d.type != kNoAnimType ? clip_frames + 1 : 0) + seconds_to_frames(p.persistence_seconds) + seconds_to_frames(p.fade_seconds);
    return d;
}

DeathResult AnimBehaviors::begin_death(AnimWorld& w, ObjectId id, const DeathParams& p, const CorpseInfo& info, SimRng& rng, uint64_t frame,
                                       uint8_t damage_kind) {
    // The draws of plan_death are AnimWorld::play's (random variant of the row's model), so planning first and then
    // playing the planned variant draws exactly what playing with a random index did.
    const DeathPlan plan = plan_death(w.contains(id) ? w.model(id) : nullptr, p, damage_kind, rng);
    return begin_death(w, id, p, plan, info, frame, damage_kind);
}

DeathResult AnimBehaviors::begin_death(AnimWorld& w, ObjectId id, const DeathParams& p, const DeathPlan& plan, const CorpseInfo& info,
                                       uint64_t frame, uint8_t damage_kind) {
    // Die step 5: animation states reset (overlay cleared, behaviour state dropped, berserker off).
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [id](const Entry& e) { return e.id == id; }), entries_.end());
    const bool has_row = w.contains(id);
    const bool spin = plan.spin;
    const int32_t type = plan.type;
    bool played = false;
    if (has_row) {
        w.clear_overlay(id);
        w.set_berserker(id, false);
    }
    if (has_row && !spin && type != kNoAnimType) {
        PlayRequest r;
        r.type = type;
        r.index = plan.variant;
        r.loop = false;
        r.blend_seconds = kDeathBlendSeconds;
        r.speed = 1.0f;
        r.lock = true;  // [port]
        played = w.play(id, r, nullptr, frame) == PlayResult::Played;
    }
    if (!played && !spin && p.remove_upon_death) {
        if (has_row) w.remove(id);
        corpses_.erase(std::remove_if(corpses_.begin(), corpses_.end(), [id](const Corpse& c) { return c.id == id; }), corpses_.end());
        return DeathResult::RemoveNow;
    }
    Corpse c;
    c.id = id;
    c.phase = spin ? CorpsePhase::SpinAway : CorpsePhase::Dying;
    c.death_type = played ? type : kNoAnimType;
    c.forever = !spin && p.persistence_seconds < 0.0f;
    c.spin_away = spin;
    c.damage_kind = damage_kind;
    c.death_frame = frame;
    c.persist_frames = seconds_to_frames(p.persistence_seconds);
    c.fade_frames = seconds_to_frames(p.fade_seconds);
    if (spin) c.phase_end = frame + seconds_to_frames(p.spin_away_seconds);
    c.info = info;
    const auto it = std::lower_bound(corpses_.begin(), corpses_.end(), id, [](const Corpse& a, ObjectId v) { return a.id < v; });
    if (it != corpses_.end() && it->id == id) *it = c;
    else corpses_.insert(it, c);
    return has_row ? DeathResult::Corpse : DeathResult::NoRow;
}

void AnimBehaviors::service(AnimWorld& w, uint64_t frame, std::vector<ObjectId>& removed) {
    // Corpse countdown (DeathBehavior::Service), ascending id.
    size_t keep = 0;
    for (size_t i = 0; i < corpses_.size(); ++i) {
        Corpse& c = corpses_[i];
        if (c.phase == CorpsePhase::Dying) {
            const bool clip_over = c.death_type == kNoAnimType || !w.contains(c.id) || w.current_type(c.id) != c.death_type ||
                                   w.current_mode(c.id) == SlotMode::Finished;
            if (clip_over) {
                c.phase = CorpsePhase::Persisting;
                c.phase_end = frame + c.persist_frames;
            }
        }
        if (c.phase == CorpsePhase::Persisting && !c.forever && frame >= c.phase_end) {
            c.phase = CorpsePhase::Fading;
            c.phase_end = frame + c.fade_frames;
        }
        if ((c.phase == CorpsePhase::Fading || c.phase == CorpsePhase::SpinAway) && frame >= c.phase_end) {
            w.remove(c.id);
            removed.push_back(c.id);
            continue;
        }
        if (keep != i) corpses_[keep] = c;
        ++keep;
    }
    corpses_.resize(keep);
}

void AnimBehaviors::hash(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(entries_.size()));
    for (const Entry& e : entries_) {
        h.i32(e.id);
        h.i32(e.flinch_prev);
        h.f32(e.flinch_weight);
        h.u64(e.timer_start);
        h.u64(e.timer_frames);
        h.u64(e.idle_countdown);
        h.f32(e.last_yaw);
        h.boolean(e.have_yaw);
        h.boolean(e.last_crouch);
        if (!e.records.empty()) {  // s78l t03 (only when present: the digest of a state without records is unchanged)
            h.u32(static_cast<uint32_t>(e.records.size()));
            for (const IdleRecord& r : e.records) {
                h.i32(r.presence);
                h.i32(r.frames);
            }
        }
    }
    h.u32(static_cast<uint32_t>(corpses_.size()));
    for (const Corpse& c : corpses_) {
        h.i32(c.id);
        h.u8(static_cast<uint8_t>(c.phase));
        h.i32(c.death_type);
        h.boolean(c.forever);
        h.boolean(c.detached);
        h.boolean(c.spin_away);
        h.u8(c.damage_kind);
        h.u64(c.death_frame);
        h.u64(c.phase_end);
    }
}

}  // namespace alamo::anim
