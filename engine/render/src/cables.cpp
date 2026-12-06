// alamo_render - #1294 Cable_Ability rope (docs/re/CABLE_ROPE.md). See beams.hpp "Cable_Ability rope". Presentation only: it
// never touches the sim, nothing is CRC'd.
#include <algorithm>
#include <cmath>

#include "alamo/render/beams.hpp"

namespace alamo::render {

namespace {
Float3 sub3(const Float3& a, const Float3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float len3(const Float3& a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
// 0x16f570: normalises in place (a zero vector stays zero).
void normalise2(float& x, float& y) {
    const float l = std::sqrt(x * x + y * y);
    if (l > 0.0f) {
        x /= l;
        y /= l;
    }
}
}  // namespace

int32_t CableRope::add_point(const Float3& p, float length_fraction, bool pinned) {
    if (!particles.empty() && len3(sub3(p, particles.back().pos)) < kCableMinLink) return last();
    Particle q;
    q.pos = q.prev = p;
    q.pinned = pinned;
    particles.push_back(q);
    if (particles.size() > 1) {
        Link l;
        l.b = static_cast<uint32_t>(particles.size() - 1);
        l.a = l.b - 1;
        l.rest = len3(sub3(particles[l.a].pos, particles[l.b].pos)) * length_fraction;
        links.push_back(l);
    }
    return last();
}

void CableRope::set_pinned(int32_t i, bool pinned) {
    if (i >= 0 && i < static_cast<int32_t>(particles.size())) particles[static_cast<size_t>(i)].pinned = pinned;
}

void CableRope::set_point(int32_t i, const Float3& p) {
    if (i >= 0 && i < static_cast<int32_t>(particles.size())) particles[static_cast<size_t>(i)].pos = p;
}

Float3 CableRope::point(int32_t i) const {
    return i >= 0 && i < static_cast<int32_t>(particles.size()) ? particles[static_cast<size_t>(i)].pos : Float3{};
}

void CableRope::step(float dt) {
    if (!(dt > 0.0f)) return;
    age += dt;
    // 0x7b2200: x' = x + (x - prev) x 0.99 + a dt^2 for the unpinned particles (a = (0, 0, gravity)).
    for (Particle& p : particles) {
        if (p.pinned) continue;
        const Float3 x = p.pos;
        p.pos.x = (x.x - p.prev.x) * kCableDamping + x.x;
        p.pos.y = (x.y - p.prev.y) * kCableDamping + x.y;
        p.pos.z = (x.z - p.prev.z) * kCableDamping + gravity * dt * dt + x.z;
        p.prev = x;
    }
    for (int32_t it = 0; it < kCableIterations; ++it) {
        // DistanceConstraintClass 0x7b3080: each unpinned end moves half the error along the link.
        for (const Link& l : links) {
            Particle& a = particles[l.b];
            Particle& b = particles[l.a];
            const Float3 d = sub3(a.pos, b.pos);
            const float len = len3(d);
            if (!(len > 0.0f)) continue;
            const float k = (len - l.rest) / len;
            if (!a.pinned) {
                a.pos.x -= d.x * 0.5f * k;
                a.pos.y -= d.y * 0.5f * k;
                a.pos.z -= d.z * 0.5f * k;
            }
            if (!b.pinned) {
                b.pos.x += d.x * 0.5f * k;
                b.pos.y += d.y * 0.5f * k;
                b.pos.z += d.z * 0.5f * k;
            }
        }
        // PlaneCollisionBody 0x7afbc0 on the unpinned particles: at or below the plane -> 0.5 under it.
        if (plane)
            for (Particle& p : particles)
                if (!p.pinned && p.pos.z - plane_z <= 1e-5f) p.pos.z = plane_z - 0.5f;
    }
}

void CableRope::color(uint8_t (&out)[4]) const {
    // The fade times are the constants of 0x6f3180 / 0x6f3800 (Cable_Fadeout_Time is never read).
    float k = 0.0f;
    if (fade > 0.0f) k = std::clamp(age / fade, 0.0f, 1.0f);
    for (uint8_t& c : out) c = static_cast<uint8_t>(std::lround(255.0f * (1.0f - k)));
}

int8_t cable_side(const Float3& user, const Float3& heading, const Float3& target) {
    const float fx = user.x + heading.x * 100.0f, fy = user.y + heading.y * 100.0f;
    const float v = (user.y - fy) * target.x - (target.y - fy) * user.x + (target.y - user.y) * fx;
    return v < 0.0f ? int8_t{1} : int8_t{0};
}

void cable_chase(CableRope& rope, int32_t index, const Float3& target, float speed, float end_speed_fraction, bool wrap, int8_t side) {
    if (index < 0 || index > rope.last()) return;
    const Float3 p = rope.point(index);
    float dx = target.x - p.x, dy = target.y - p.y;  // the height is never changed
    float dist = std::sqrt(dx * dx + dy * dy);
    if (dist > 0.0f) {
        dx /= dist;
        dy /= dist;
    }
    // ledger: consumes Cable_Ability.Cable_End_Speed_Fraction
    const float cap = speed * 0.2f * end_speed_fraction;
    if (cap <= dist) dist = cap;
    float mx = dx * dist, my = dy * dist;
    if (wrap) {
        float px = -dy, py = dx;  // across the line to the target
        normalise2(px, py);
        const bool cond = ((p.y - (py + p.y)) * target.x - (target.y - (py + p.y)) * p.x) + (target.y - p.y) * (px + p.x) >= 0.0f;
        float ax, ay, bx, by;  // c8 / d8 of 0x6f2490
        if (cond) {
            ax = dx * 0.1f - px * 0.9f, ay = dy * 0.1f - py * 0.9f;
            bx = px * 0.9f + dx * 0.1f, by = dy * 0.1f + py * 0.9f;
        } else {
            ax = px * 0.9f + dx * 0.1f, ay = dy * 0.1f + py * 0.9f;
            bx = dx * 0.1f - px * 0.9f, by = dy * 0.1f - py * 0.9f;
        }
        normalise2(ax, ay);
        normalise2(bx, by);
        const float h = dist * 0.5f;
        if (side == 0) {
            mx = bx * h, my = by * h;
        } else {
            mx = ax * h, my = ay * h;
        }
    }
    rope.set_point(index, {p.x + mx, p.y + my, p.z});
}

// ------------------------------------------------------------------------------------------------ animation
void CableAnimator::clear() {
    states_.clear();
    draws_.clear();
    started_ = false;
    last_tick_ = 0;
}

const CableRope* CableAnimator::rope(uint64_t key) const {
    const auto it = states_.find(key);
    return it == states_.end() ? nullptr : &it->second.rope;
}

// One service of a listed cable (`counter` = the state's counter after this service).
void CableAnimator::service(State& s, const BeamInstance& b, int32_t counter) {
    CableRope& r = s.rope;
    const BeamStyle& st = b.style;
    if (b.phase == kCableDropping) {  // 0x6f3180
        cable_chase(r, 0, b.end, b.speed, st.cable_end_speed_fraction, false, 0);
        if (static_cast<float>(counter) < st.cable_drop) {
            // ledger: consumes Cable_Ability.Cable_Length_Fraction
            const int32_t before = r.last();
            const int32_t i = r.add_point(b.start, st.cable_length_fraction, true);
            if (i != before && i > 1) r.set_pinned(i - 1, false);
        } else {
            r.set_pinned(r.last(), true);
            r.set_point(r.last(), b.start);
            r.set_pinned(0, true);
        }
        if (s.side < 0) s.side = cable_side(b.start, b.heading, b.end);
    } else if (b.phase == kCableWrapping || b.phase == kCableHolding) {  // 0x6f3800 / 0x6f2d50 state 5
        if (s.last.phase == kCableDropping) r.set_pinned(r.last(), false);  // 0x6f3180 at Drop + Pull
        if (b.phase == kCableHolding && s.last.phase == kCableWrapping) r.fade = kCableFadeWrapped;  // past 30 wrapping services
        const int8_t side = s.side < 0 ? int8_t{0} : s.side;
        cable_chase(r, 0, b.end, b.speed, st.cable_end_speed_fraction, false, side);
        cable_chase(r, r.last(), b.end, b.speed, st.cable_end_speed_fraction, true, side);
    }
    s.last = b;
}

void CableAnimator::step(uint64_t tick, std::span<const BeamInstance> cables) {
    constexpr float dt = 1.0f / 30.0f;
    uint64_t adv = 0;
    if (!started_) {
        started_ = true;
        last_tick_ = tick;
    } else if (tick > last_tick_) {
        adv = std::min<uint64_t>(tick - last_tick_, BeamAnimator::kMaxCatchUp);
        last_tick_ = tick;
    } else if (tick < last_tick_) {  // the sim restarted: start over
        states_.clear();
        last_tick_ = tick;
    }
    for (auto& [key, s] : states_) {
        if (!s.live) continue;
        const BeamInstance* b = nullptr;
        for (const BeamInstance& c : cables)
            if (c.key == key) b = &c;
        if (b) continue;
        // let go (0x6f2a30 / 0x6f3180 / 0x6f3800 / 0x6f2d50 state 6): both ends free, the ground plane removed, fading;
        // past the wrapping the fade is 70 s, else 35 s [port: 0x6f2a30 leaves the fade at 0].
        CableRope& r = s.rope;
        s.live = false;
        r.fading = true;
        r.plane = false;
        r.set_pinned(0, false);
        r.set_pinned(r.last(), false);
        if (s.last.phase == kCableWrapping || s.last.phase == kCableHolding) r.fade = kCableFadeWrapped;
        else if (r.fade <= 0.0f) r.fade = kCableFadeLost;
    }
    // 0x6f34d0: the end at the user, the ground plane 20 above the target, gravity -10, a first pull of the end.
    auto start = [&](const BeamInstance& b) {
        State& s = states_[b.key];
        s = State{};
        s.rope.add_point(b.start, 1.0f, true);
        s.rope.plane = true;
        s.rope.plane_z = b.end.z + kCablePlaneLift;
        s.rope.gravity = kCableGravity;
        cable_chase(s.rope, 0, b.end, b.speed, b.style.cable_end_speed_fraction, false, 0);
        s.last = b;
        s.last.phase = kCableDropping;
    };
    for (const BeamInstance& b : cables) {
        auto it = states_.find(b.key);
        if (it == states_.end() || !it->second.live) {  // new, or a new cable on a key whose old one still fades
            start(b);
            continue;
        }
        State& s = it->second;
        for (uint64_t i = 0; i < adv; ++i) {
            service(s, b, b.counter - static_cast<int32_t>(adv - 1 - i));
            s.rope.step(dt);
        }
    }
    for (auto& [key, s] : states_)
        if (!s.live)
            for (uint64_t i = 0; i < adv; ++i) s.rope.step(dt);
    std::erase_if(states_, [](const auto& kv) { return !kv.second.live && kv.second.rope.finished(); });
    draws_.clear();
    for (const auto& [key, s] : states_) {
        CableDraw d;
        for (const CableRope::Particle& p : s.rope.particles) d.points.push_back(p.pos);
        const BeamStyle& st = s.last.style;
        // ledger: consumes Cable_Ability.Cable_Width
        d.width = st.width;
        // ledger: consumes Cable_Ability.Cable_Texture_Name
        d.texture = st.texture;
        // ledger: consumes Cable_Ability.Cable_Render_Mode
        d.blend = st.blend;
        s.rope.color(d.color);
        draws_.push_back(std::move(d));
    }
}

}  // namespace alamo::render
