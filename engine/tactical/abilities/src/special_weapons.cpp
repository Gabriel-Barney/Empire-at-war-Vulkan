#include "alamo/tactical/abilities/special_weapons.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"

#include <algorithm>

#include "alamo/core/dmath.hpp"
#include "alamo/core/sim_crc.hpp"

namespace alamo::tactical::abilities {

namespace {
float length(Vec3 v) { return dmath::sqrt(dot(v, v)); }
}  // namespace

SpecialWeaponSystem::SpecialWeaponSystem(std::vector<SpecialWeaponDesc> descs, SpecialWeaponConfig config)
    : descs_(std::move(descs)), cfg_(config) {}

uint32_t SpecialWeaponSystem::add_desc(const SpecialWeaponDesc& d) {
    descs_.push_back(d);
    return static_cast<uint32_t>(descs_.size() - 1);
}

int32_t SpecialWeaponSystem::find(ObjectId id) const {
    const auto it = std::lower_bound(packs_.begin(), packs_.end(), id, [](const Pack& p, ObjectId v) { return p.id < v; });
    return (it == packs_.end() || it->id != id) ? -1 : static_cast<int32_t>(it - packs_.begin());
}
SpecialWeaponSystem::Pack* SpecialWeaponSystem::pack(ObjectId id) {
    const int32_t i = find(id);
    return i < 0 ? nullptr : &packs_[static_cast<size_t>(i)];
}
const SpecialWeaponSystem::Pack* SpecialWeaponSystem::pack(ObjectId id) const {
    const int32_t i = find(id);
    return i < 0 ? nullptr : &packs_[static_cast<size_t>(i)];
}

uint32_t SpecialWeaponSystem::frames_of(float seconds, bool round) const {
    const float f = static_cast<float>(cfg_.fps) * seconds + (round ? 0.5f : 0.0f);
    return f > 0.0f ? static_cast<uint32_t>(frames_trunc(f)) : 0u;
}

uint32_t SpecialWeaponSystem::recharge_frames(const SpecialWeaponDesc& d) const {
    // int(fps x recharge), truncated: the lobbing fire 0x4ea3f0 [H] and restart. The object fire rounds (0x491770, #487).
    return frames_of(d.recharge_seconds, false);
}

void SpecialWeaponSystem::event(SwEventKind k, const Pack& p, uint32_t frame, int32_t value, ObjectId target, Vec3 point) {
    SpecialWeaponEvent e;
    e.kind = k;
    e.id = p.id;
    e.target = target;
    e.value = value;
    e.frame = frame;
    e.point = point;
    events_.push_back(e);
}

bool SpecialWeaponSystem::add(ObjectId id, uint32_t desc, int32_t owner, uint32_t frame) {
    if (desc >= descs_.size() || find(id) >= 0) return false;
    const SpecialWeaponDesc& d = descs_[desc];
    Pack p;
    p.id = id;
    p.desc = desc;
    p.owner = owner;
    p.start = frame;
    p.ready = cfg_.start_charged ? frame : frame + recharge_frames(d);
    p.ready_signalled = cfg_.start_charged ? 1 : 0;
    if (d.kinds & kSwTsw) p.tsw = kTswIdle;
    const auto it = std::lower_bound(packs_.begin(), packs_.end(), id, [](const Pack& q, ObjectId v) { return q.id < v; });
    packs_.insert(it, p);
    return true;
}

bool SpecialWeaponSystem::add_duplicate(ObjectId id) {
    Pack* p = pack(id);
    if (!p) return false;
    ++p->count;
    return true;
}

uint32_t SpecialWeaponSystem::recharge_counter(ObjectId id) const {
    const Pack* p = pack(id);
    return p ? p->count : 0u;
}

void SpecialWeaponSystem::remove(ObjectId id) {
    const int32_t i = find(id);
    if (i >= 0) packs_.erase(packs_.begin() + i);
}

size_t SpecialWeaponSystem::prune(const std::function<bool(ObjectId id)>& keep) {
    const size_t before = packs_.size();
    std::erase_if(packs_, [&keep](const Pack& p) { return !keep(p.id); });
    return before - packs_.size();
}

bool SpecialWeaponSystem::set_owner(ObjectId id, int32_t owner) {
    Pack* p = pack(id);
    if (!p) return false;
    p->owner = owner;
    return true;
}

uint8_t SpecialWeaponSystem::kinds(ObjectId id) const {
    const Pack* p = pack(id);
    return p ? descs_[p->desc].kinds : uint8_t{0};
}

// ---- pack (SCRIPT_GAPS conventions / §1.6) ----

float SpecialWeaponSystem::readiness_of(const Pack& p, uint32_t frame) const {
    // 0x4914e0 [H]: 1.0 when now >= ready, else clamp((now - start) / (ready - start), 0, 1).
    if (frame >= p.ready) return 1.0f;
    const int64_t span = static_cast<int64_t>(p.ready) - static_cast<int64_t>(p.start);
    if (span <= 0) return 1.0f;
    const float r = static_cast<float>(static_cast<int64_t>(frame) - static_cast<int64_t>(p.start)) / static_cast<float>(span);
    return std::clamp(r, 0.0f, 1.0f);
}

float SpecialWeaponSystem::readiness(ObjectId id, uint32_t frame) const {
    const Pack* p = pack(id);
    if (!p || !(descs_[p->desc].kinds & (kSwSpecialWeapon | kSwLobbing))) return -1.0f;
    return readiness_of(*p, frame);
}

bool SpecialWeaponSystem::targeting(ObjectId id) const {
    const Pack* p = pack(id);
    return p && p->targeting_flag != 0;
}

uint32_t SpecialWeaponSystem::ready_frame(ObjectId id) const {
    const Pack* p = pack(id);
    return p ? p->ready : 0u;
}

bool SpecialWeaponSystem::begin_targeting(ObjectId id, uint32_t frame) {
    Pack* p = pack(id);
    if (!p || !(descs_[p->desc].kinds & kSwSpecialWeapon)) return false;
    if (p->targeting_flag) {  // a second call toggles off and fails [H]
        p->targeting_flag = 0;
        event(SwEventKind::TargetingOff, *p, frame);
        return false;
    }
    if (cfg_.space)  // space: one targeting SPECIAL_WEAPON per owner (the local-player "already targeting" sound)
        for (const Pack& q : packs_)
            if (&q != p && q.owner == p->owner && q.targeting_flag && (descs_[q.desc].kinds & kSwSpecialWeapon)) return false;
    p->targeting_flag = 1;
    event(SwEventKind::TargetingOn, *p, frame);
    return true;
}

void SpecialWeaponSystem::queue_volley(Pack& p, const SpecialWeaponDesc& d, ObjectId target, Vec3 point, bool at_point, uint32_t frame,
                                       bool round_gap) {
    p.pulses_left = std::max(1, d.pulse_count);
    p.pulse_gap = frames_of(d.pulse_delay_seconds, round_gap);  // #487: the object fire's 0x491770 rounds [H]
    p.pulse_index = 0;
    p.next_pulse = frame;
    p.shot_target = target;
    p.shot_point = point;
    p.at_point = at_point ? 1 : 0;
}

bool SpecialWeaponSystem::can_target(ObjectId id, ObjectId target, const SpecialWeaponWorld& w) const {
    // 0x491f80 [H]: target not flagged, not allied, categories in Special_Weapon_Valid_Targets; not self.
    const Pack* p = pack(id);
    if (!p || target == kNoObject || target == id) return false;
    const SpecialWeaponDesc& d = descs_[p->desc];
    if (!(d.kinds & kSwSpecialWeapon)) return false;
    if (w.target_flagged && w.target_flagged(target)) return false;
    if (w.owner_of && !w.world->hostile(p->owner, w.owner_of(target))) return false;
    const uint64_t cats = w.category_mask ? w.category_mask(target) : ~uint64_t{0};
    return (cats & d.valid_targets) != 0;
}

bool SpecialWeaponSystem::fire_at_object(ObjectId id, ObjectId target, uint32_t frame, const SpecialWeaponWorld& w) {
    // 0x491cd0 [H]: ready, then the target tests (can_target, 0x491f80).
    Pack* p = pack(id);
    if (!p || readiness_of(*p, frame) < 1.0f || !can_target(id, target, w)) return false;
    const SpecialWeaponDesc& d = descs_[p->desc];
    // 0x491770 [H]: restart (start = now, ready = now + int(fps x R + 0.5)), targeting off, the weapon event (the volley).
    // #487: R = 0x373630(type, obj) [H] = Projectile_Fire_Recharge_Seconds / the pack's counter (float).
    p->start = frame;
    p->ready = frame + frames_of(d.recharge_seconds / static_cast<float>(p->count), true);
    p->ready_signalled = 0;
    p->targeting_flag = 0;
    queue_volley(*p, d, target, {}, false, frame, true);
    event(SwEventKind::Fired, *p, frame, d.target_action_index, target);
    return true;
}

bool SpecialWeaponSystem::fire_lobbing_at(ObjectId id, Vec3 point, uint32_t frame, const SpecialWeaponWorld& w) {
    // 0x4ea3f0 [H]: the owner's tactical data, base power when Requires_Base_Power; no range / ally / fog check.
    Pack* p = pack(id);
    if (!p) return false;
    const SpecialWeaponDesc& d = descs_[p->desc];
    if (!(d.kinds & kSwLobbing)) return false;
    if (p->owner < 0) return false;
    if (d.requires_base_power && w.base_power && !w.base_power(p->owner)) return false;
    p->targeting_flag = 0;
    p->start = frame;
    p->ready = frame + recharge_frames(d);
    p->ready_signalled = 0;
    // the WeaponBehavior charges and fires the order (TACTICAL_COMBAT §3.1.1); [port] the point volley only for an
    // object without one.
    if (!(w.fire_at_position && w.fire_at_position(id, point))) queue_volley(*p, d, kNoObject, point, true, frame, false);
    event(SwEventKind::Fired, *p, frame, d.target_action_index, kNoObject, point);
    return true;
}

bool SpecialWeaponSystem::restart(ObjectId id, uint32_t frame, float seconds) {
    Pack* p = pack(id);
    if (!p) return false;
    const SpecialWeaponDesc& d = descs_[p->desc];
    p->start = frame;
    p->ready = frame + (seconds < 0.0f ? recharge_frames(d) : frames_of(seconds, false));
    p->ready_signalled = p->ready <= frame ? 1 : 0;
    return true;
}

// ---- TSW (§1.2) ----

int32_t SpecialWeaponSystem::tsw_state(ObjectId id) const {
    const Pack* p = pack(id);
    return p ? p->tsw : -1;
}

ObjectId SpecialWeaponSystem::tsw_target(ObjectId id) const {
    const Pack* p = pack(id);
    return p ? p->tsw_target : kNoObject;
}

float SpecialWeaponSystem::tsw_eta_seconds(ObjectId id, Vec3 position) const {
    const Pack* p = pack(id);
    if (!p || p->tsw != kTswArming || p->desc >= descs_.size()) return -1.0e30f;
    const SpecialWeaponDesc& d = descs_[p->desc];
    // 0x42b735: speech checks start on the step reaching top speed. Prime the previous
    // sample for that step so a crossing on the first full-speed frame is heard.
    if (!(d.max_speed > 0.0f) || p->tsw_speed + d.max_thrust < d.max_speed) return -1.0e30f;
    const float remaining = std::max(0.0f, length(position - p->tsw_target_pos) - d.tsw_attack_distance);
    return remaining / d.max_speed / 30.0f - 1.0f - 1.0f;
}

void SpecialWeaponSystem::set_tsw_state(Pack& p, int32_t s, uint32_t frame) {
    if (p.tsw == s) return;
    p.tsw = s;
    event(SwEventKind::TswState, p, frame, s, p.tsw_target);
}

bool SpecialWeaponSystem::tsw_fire(ObjectId id, bool planet_ok, uint32_t frame) {
    Pack* p = pack(id);
    if (!p || p->tsw != kTswReady || p->tsw_target == kNoObject || !planet_ok) return false;
    const SpecialWeaponDesc& d = descs_[p->desc];
    set_tsw_state(*p, kTswPowerUp, frame);
    const float f = 30.0f * d.tsw_power_up_seconds;  // int(30 x seconds) [H]
    p->countdown = f > 0.0f ? trunc_i32(f) : 0;
    event(SwEventKind::TswFiring, *p, frame, 0, p->tsw_target);
    return true;
}

void SpecialWeaponSystem::tsw_service(Pack& p, const SpecialWeaponDesc& d, uint32_t frame, SimRng& rng, const SpecialWeaponWorld& w) {
    auto find_target = [&]() {
        ObjectId t = kNoObject;
        Vec3 tp;
        if (w.find_tsw_target && w.find_tsw_target(p.id, t, tp) && t != kNoObject) {
            p.tsw_target = t;
            p.tsw_target_pos = tp;
            return true;
        }
        return false;
    };
    // Placement toward the target at distance `dist` (z per TSW_Start_Pos_Match_Targets_Z), facing it.
    auto place_at = [&](float dist) {
        const Vec3 cur = w.position ? w.position(p.id) : Vec3{};
        Vec3 dir = cur - p.tsw_target_pos;
        dir.z = 0.0f;
        float len = length(dir);
        if (!(len > 0.0f)) {
            dir = Vec3{-1.0f, 0.0f, 0.0f};  // [port] coincident: approach from -x
            len = 1.0f;
        }
        dir = dir * (1.0f / len);
        Vec3 pos = p.tsw_target_pos + dir * dist;
        pos.z = d.tsw_match_target_z ? p.tsw_target_pos.z + d.tsw_z_adjust : cur.z;
        const Vec3 facing{-dir.x, -dir.y, 0.0f};
        if (w.place) w.place(p.id, pos, facing);
        return pos;
    };
    if (p.tsw_init == 2) return;  // spent: the dummy is dead, it never re-arms (§3)
    if (!p.tsw_init) {
        // First service (§1.2): with a target dummy, placed toward it; the battle attacker starts ready.
        if (!find_target()) {
            set_tsw_state(p, kTswSearch, frame);
            return;  // retried next service (initialised once a target exists [port])
        }
        p.tsw_init = 1;
        const bool attacker = w.is_battle_attacker && w.is_battle_attacker(p.owner);
        const Vec3 at = place_at(attacker ? d.tsw_attack_distance : d.tsw_start_distance);
        event(SwEventKind::TswPlaced, p, frame, attacker ? 1 : 0, p.tsw_target, at);
        set_tsw_state(p, attacker ? kTswReady : kTswAcquired, frame);
        if (attacker) event(SwEventKind::TswReady, p, frame, 0, p.tsw_target);
        return;
    }
    switch (p.tsw) {
        case kTswIdle:
        case kTswSearch:
            if (find_target()) set_tsw_state(p, kTswAcquired, frame);
            break;
        case kTswAcquired: set_tsw_state(p, kTswArming, frame); break;
        case kTswArming:
        case kTswReady: {
            // FoC 0x42ab4a / 0x42abf4 set opposite signs for the two states. 0x42b560 tests
            // the pre-step 3D distance after moving, so ready is not a snap to the ring.
            const bool arming = p.tsw == kTswArming;
            const Vec3 cur = w.position ? w.position(p.id) : Vec3{};
            const Vec3 to_target = p.tsw_target_pos - cur;
            const float dist = length(to_target);
            const float thrust = arming ? d.max_thrust : -d.max_thrust;
            p.tsw_speed = std::clamp(p.tsw_speed + thrust, 0.0f, std::max(0.0f, d.max_speed));
            if (p.tsw_speed > 0.0f && dist > 0.0f && w.place) {
                const Vec3 dir = to_target * (1.0f / dist);
                Vec3 facing{dir.x, dir.y, 0.0f};
                const float planar = length(facing);
                if (planar > 0.0f) facing = facing * (1.0f / planar);
                w.place(p.id, cur + dir * p.tsw_speed, facing);
            }
            if (arming && dist <= d.tsw_attack_distance) {
                set_tsw_state(p, kTswReady, frame);
                event(SwEventKind::TswReady, p, frame, 0, p.tsw_target);
            }
            break;
        }
        case kTswPowerUp:
            if ((p.countdown = dec_wrap(p.countdown)) <= 0) set_tsw_state(p, kTswFire, frame);
            break;
        case kTswFire: set_tsw_state(p, kTswAttackAnim, frame); break;  // state 6: one service (TSW_PLANET_DESTROY §3)
        case kTswAttackAnim: {  // state 7: attack animation (anim 5) + SFXEvent_Fire, countdown, one service
            event(SwEventKind::TswAttackAnim, p, frame, 5, p.tsw_target);
            const float f = 30.0f * d.tsw_attack_anim_seconds;
            p.countdown = f > 0.0f ? trunc_i32(f) : 0;
            set_tsw_state(p, kTswAttackWait, frame);
            break;
        }
        case kTswAttackWait:
            if ((p.countdown = dec_wrap(p.countdown)) <= 0) set_tsw_state(p, kTswDestruction, frame);
            break;
        case kTswDestruction: {
            // TSW_PLANET_DESTROY §4: state := 10 first, countdown := the debris delay; then the Death_Explosions pick
            // (synced 0x1ffb40; no draw for one entry) and the destruction (the host: explosion, dummy kill, galaxy).
            set_tsw_state(p, kTswDebrisWait, frame);
            p.countdown = d.tsw_debris_delay_frames;
            const uint32_t n = w.debris_choices ? w.debris_choices(p.tsw_target) : 0u;
            p.debris_pick = n > 1 ? rng.range_int(0, static_cast<int32_t>(n) - 1) : (n == 1 ? 0 : -1);
            p.debris_pending = 1;
            p.debris_frame = frame;
            event(SwEventKind::TswPlanetDestroyed, p, frame, p.debris_pick, p.tsw_target, p.tsw_target_pos);
            break;
        }
        case kTswDebrisWait:  // §3: countdown; at 0 every Death_By_TSW_Replacements entry, then the post-destruction wait
            if ((p.countdown = dec_wrap(p.countdown)) <= 0) {
                p.debris_pending = 0;
                event(SwEventKind::TswDebris, p, frame, p.debris_pick, p.tsw_target, p.tsw_target_pos);
                p.countdown = d.tsw_post_destruction_frames;
                set_tsw_state(p, kTswPostWait, frame);
            }
            break;
        case kTswPostWait:
            if ((p.countdown = dec_wrap(p.countdown)) <= 0) set_tsw_state(p, kTswRelease, frame);
            break;
        case kTswRelease:  // 0x42a7b0 state 13: state 0, target cleared, screen effect off, hold released with replay
            p.tsw_init = 2;
            set_tsw_state(p, kTswIdle, frame);
            event(SwEventKind::TswDone, p, frame, 0, p.tsw_target);
            p.tsw_target = kNoObject;
            break;
        default: break;
    }
}

uint32_t SpecialWeaponSystem::victory_holds() const {
    uint32_t n = 0;
    for (const Pack& p : packs_) n += tsw_holds_victory(p.tsw) ? 1u : 0u;
    return n;
}

ObjectId SpecialWeaponSystem::first_tsw() const {
    for (const Pack& p : packs_)
        if (p.desc < descs_.size() && (descs_[p.desc].kinds & kSwTsw)) return p.id;
    return kNoObject;
}

bool SpecialWeaponSystem::tsw_spent(ObjectId id) const {
    const Pack* p = pack(id);
    return p && p->tsw_init == 2;
}

// ---- tick ----

void SpecialWeaponSystem::tick(uint32_t frame, SimRng& rng, const SpecialWeaponWorld& w, const StreamOf* stream_of) {
    clear_outputs();
    for (size_t i = 0; i < packs_.size(); ++i) {
        Pack& p = packs_[i];
        const SpecialWeaponDesc& d = descs_[p.desc];
        // Volley pulses due this frame (Projectile_Fire_Pulse_Delay_Seconds apart [M]).
        while (p.pulses_left > 0 && frame >= p.next_pulse) {
            SpecialWeaponShot s;
            s.weapon = p.id;
            s.owner = p.owner;
            s.projectile = d.projectile;
            s.target = p.shot_target;
            s.point = p.shot_point;
            s.at_point = p.at_point != 0;
            s.pulse = p.pulse_index++;
            shots_.push_back(s);
            --p.pulses_left;
            p.next_pulse = p.next_pulse + p.pulse_gap;  // no delay: the whole volley this frame
        }
        if ((d.kinds & (kSwSpecialWeapon | kSwLobbing)) && !p.ready_signalled && frame >= p.ready) {
            p.ready_signalled = 1;
            event(SwEventKind::Ready, p, frame);
        }
        if (p.tsw >= 0) {
            if (stream_of && *stream_of) {  // this pack's own stream
                SimRng own = (*stream_of)(p.id);
                tsw_service(p, d, frame, own, w);
            } else {
                tsw_service(p, d, frame, rng, w);
            }
        }
    }
}

void SpecialWeaponSystem::hash(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(packs_.size()));
    for (const Pack& p : packs_) {
        h.i32(p.id);
        h.u32(p.desc);
        h.i32(p.owner);
        h.u32(p.start);
        h.u32(p.ready);
        h.u8(p.targeting_flag);
        h.u8(p.ready_signalled);
        h.u32(p.count);  // #487
        h.u32(p.pulse_gap);
        h.i32(p.pulses_left);
        h.u32(p.pulse_index);
        h.u32(p.next_pulse);
        h.i32(p.shot_target);
        h.f32(p.shot_point.x);
        h.f32(p.shot_point.y);
        h.f32(p.shot_point.z);
        h.u8(p.at_point);
        h.i32(p.tsw);
        h.u8(p.tsw_init);
        h.i32(p.tsw_target);
        h.f32(p.tsw_target_pos.x);
        h.f32(p.tsw_target_pos.y);
        h.f32(p.tsw_target_pos.z);
        if (p.tsw >= 0) h.f32(p.tsw_speed);
        h.i32(p.countdown);
        h.i32(p.debris_pick);
        h.u32(p.debris_frame);
        h.u8(p.debris_pending);
    }
}

}  // namespace alamo::tactical::abilities
