#include "alamo/game/battle_fx.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"
#include "alamo/tactical/abilities/special_weapons.hpp"

namespace alamo::game {

namespace ta = tactical::abilities;
using tactical::Vec3;

namespace {
constexpr const char* kStationMarker = "Space Station Position";  // MARKERS.XML (Behavior MARKER)

Vec3 position_of(const objects::ObjectStore& store, objects::ObjectHandle h) {
    const auto p = store.position(h);
    return {p.x, p.y, p.z};
}
}  // namespace

std::vector<TswCue> tsw_cues(std::span<const ta::SpecialWeaponEvent> events, const objects::ObjectStore& store) {
    std::vector<TswCue> out;
    for (const ta::SpecialWeaponEvent& e : events) {
        TswCue c;
        objects::ObjectId id = objects::kNoObjectId;
        switch (e.kind) {
            case ta::SwEventKind::TswFiring:
                c.kind = TswCue::Kind::Firing;
                id = e.id;
                break;
            case ta::SwEventKind::TswAttackAnim:
                c.kind = TswCue::Kind::AttackAnim;
                id = e.id;
                break;
            case ta::SwEventKind::TswPlanetDestroyed:  // §4 step 3: no target dummy -> no explosion, shake or sound
                c.kind = TswCue::Kind::PlanetDestroyed;
                id = e.target;
                break;
            case ta::SwEventKind::LobChargeup:  // S8 t31
                c.kind = TswCue::Kind::LobChargeup;
                id = e.id;
                break;
            case ta::SwEventKind::LobCharged:
                c.kind = TswCue::Kind::LobCharged;
                id = e.id;
                break;
            default: continue;
        }
        if (id == ta::kNoObject) continue;
        const objects::ObjectHandle h = store.find(id);
        if (!store.exists(h)) continue;  // the dummy killed this tick is dead but not flushed yet
        c.object = id;
        c.type = store.type(h);
        if (c.kind == TswCue::Kind::PlanetDestroyed) {
            c.position = e.point;
            c.pick = e.value;
        } else {
            const auto p = store.position(h);
            c.position = {p.x, p.y, p.z};
            c.target = e.target == ta::kNoObject ? objects::kNoObjectId : e.target;
        }
        if (c.kind == TswCue::Kind::Firing) {
            if (const objects::ObjectHandle dummy = store.find(c.target); store.exists(dummy)) c.target_position = position_of(store, dummy);
            if (const objects::TypeIndex marker = store.object_types().resolve_name(kStationMarker); marker != objects::kNone)
                for (const objects::ObjectHandle m : store.find_all_of_type(marker))
                    if (!c.station_position && store.alive(m)) c.station_position = position_of(store, m);
        }
        if (c.kind == TswCue::Kind::LobChargeup || c.kind == TswCue::Kind::LobCharged) {
            c.target = objects::kNoObjectId;
            c.frame = e.frame;
        }
        out.push_back(c);
    }
    return out;
}

void track_lob_chargeups(std::vector<TswCue>& active, std::span<const TswCue> cues) {
    for (const TswCue& c : cues) {
        if (c.kind != TswCue::Kind::LobChargeup && c.kind != TswCue::Kind::LobCharged) continue;
        std::erase_if(active, [&c](const TswCue& a) { return a.object == c.object; });
        if (c.kind == TswCue::Kind::LobChargeup) active.push_back(c);
    }
}

// ---- §11.1 noise and envelopes --------------------------------------------------------------------------------------
namespace {

constexpr std::array<uint8_t, 256> kPerm = {
    151, 160, 137, 91,  90,  15,  131, 13,  201, 95,  96,  53,  194, 233, 7,   225, 140, 36,  103, 30,  69,  142, 8,   99,  37,  240,
    21,  10,  23,  190, 6,   148, 247, 120, 234, 75,  0,   26,  197, 62,  94,  252, 219, 203, 117, 35,  11,  32,  57,  177, 33,  88,
    237, 149, 56,  87,  174, 20,  125, 136, 171, 168, 68,  175, 74,  165, 71,  134, 139, 48,  27,  166, 77,  146, 158, 231, 83,  111,
    229, 122, 60,  211, 133, 230, 220, 105, 92,  41,  55,  46,  245, 40,  244, 102, 143, 54,  65,  25,  63,  161, 1,   216, 80,  73,
    209, 76,  132, 187, 208, 89,  18,  169, 200, 196, 135, 130, 116, 188, 159, 86,  164, 100, 109, 198, 173, 186, 3,   64,  52,  217,
    226, 250, 124, 123, 5,   202, 38,  147, 118, 126, 255, 82,  85,  212, 207, 206, 59,  227, 47,  16,  58,  17,  182, 189, 28,  42,
    223, 183, 170, 213, 119, 248, 152, 2,   44,  154, 163, 70,  221, 153, 101, 155, 167, 43,  172, 9,   129, 22,  39,  253, 19,  98,
    108, 110, 79,  113, 224, 232, 178, 185, 112, 104, 218, 246, 97,  228, 251, 34,  242, 193, 238, 210, 144, 12,  191, 179, 162, 241,
    81,  51,  145, 235, 249, 14,  239, 107, 49,  192, 214, 31,  181, 199, 106, 157, 184, 84,  204, 176, 115, 121, 50,  45,  127, 4,
    150, 254, 138, 236, 205, 93,  222, 114, 67,  29,  24,  72,  243, 141, 128, 195, 78,  66,  215, 61,  156, 180};

int perm(int i) { return kPerm[static_cast<size_t>(i & 255)]; }  // the table stored twice = index mod 256
float fade(float f) { return f * f * (3.0f - 2.0f * f); }        // cubic 3f^2 - 2f^3 (not the 2002 quintic)
float lerp(float t, float a, float b) { return a + t * (b - a); }
float grad(int hash, float x, float y, float z) {
    const int h = hash & 15;
    const float u = h < 8 ? x : y;
    const float v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
    return ((h & 1) != 0 ? -u : u) + ((h & 2) != 0 ? -v : v);
}
float smooth(float u) { return 3.0f * u * u - 2.0f * u * u * u; }
Vec3 normalized(Vec3 v) {
    const float l = std::sqrt(tactical::dot(v, v));
    return l > 0.0f ? v * (1.0f / l) : Vec3{};
}

}  // namespace

std::span<const uint8_t, 256> perlin_permutation() { return kPerm; }

float improved_noise(float x, float y, float z) {
    const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const int X = static_cast<int>(fx) & 255, Y = static_cast<int>(fy) & 255, Z = static_cast<int>(fz) & 255;
    x -= fx;
    y -= fy;
    z -= fz;
    const float u = fade(x), v = fade(y), w = fade(z);
    const int A = perm(X) + Y, AA = perm(A) + Z, AB = perm(A + 1) + Z;
    const int B = perm(X + 1) + Y, BA = perm(B) + Z, BB = perm(B + 1) + Z;
    return lerp(w,
                lerp(v, lerp(u, grad(perm(AA), x, y, z), grad(perm(BA), x - 1.0f, y, z)),
                     lerp(u, grad(perm(AB), x, y - 1.0f, z), grad(perm(BB), x - 1.0f, y - 1.0f, z))),
                lerp(v, lerp(u, grad(perm(AA + 1), x, y, z - 1.0f), grad(perm(BA + 1), x - 1.0f, y, z - 1.0f)),
                     lerp(u, grad(perm(AB + 1), x, y - 1.0f, z - 1.0f), grad(perm(BB + 1), x - 1.0f, y - 1.0f, z - 1.0f))));
}

float noise_fbm(float x, float y, float z) {
    float f = 1.0f, sum = 0.0f;
    for (int i = 0; i < 3; ++i) {
        x *= f;
        y *= f;
        z *= f;
        sum += improved_noise(x, y, z) / f;
        f *= 1.9f;
    }
    return sum;
}

float shake_ease(float t, float ease_in, float ease_out) {
    const float a = std::clamp(ease_in, 0.0f, 1.0f), b = std::clamp(ease_out, 0.0f, 1.0f);
    const float e = 1.0f - b;
    const float lo = std::min(a, e), hi = std::max(a, e);
    if (t < lo) return t <= 0.0f ? 0.0f : smooth(t / lo);
    if (t <= hi) return 1.0f;
    if (t >= 1.0f) return 0.0f;
    return 1.0f - smooth((t - hi) / (1.0f - hi));
}

float shot_accel(float s, float a, float b) {
    const float e = 1.0f - b;
    const float denom = 2.0f - a - b;
    if (!(denom > 0.0f)) return s;  // a = b = 1: no constant phase (not used by the TSW shot) [port]
    const float v = 2.0f / denom;
    if (s < a) return v * s * s / (2.0f * a);
    if (s < e || !(b > 0.0f)) return v * a / 2.0f + (s - a) * v;
    return v * a / 2.0f + (e - a) * v + v * (s - s * s / 2.0f - e + e * e / 2.0f) / b;
}

ShakeEffect explosion_shake(float jitter, float distance, int32_t noise_draw) {
    ShakeEffect e;  // stored straight in: the ranged-parameter limits (amplitude <= 1000, roll <= 90) are not applied
    e.x_amplitude = jitter * 500.0f / distance;
    e.y_amplitude = jitter * 500.0f / distance;
    e.roll_amplitude = jitter * 30.0f / distance;
    e.frequency = static_cast<float>(kCinematicFps) * jitter * 11.0f;
    e.noise_offset = static_cast<float>(noise_draw) / 50.0f;
    e.ease_in = 0.0f;
    e.ease_out = 0.25f;
    return e;
}

ShakeEffect handheld_shake(int32_t duration) {
    ShakeEffect e;  // 0x4ab060 by name, the template of the constructor 0x499560
    e.x_amplitude = 20.0f;
    e.y_amplitude = 20.0f;
    e.frequency = 10.0f / 1000.0f * static_cast<float>(duration);  // +0x2b0 / 1000 x duration
    e.ease_in = 0.0f;
    e.ease_out = 0.1f;
    return e;
}

float explosion_jitter_factor(const objects::GameObjectTypes& types, objects::TypeIndex explosion) {
    static const uint32_t f = objects::find_type_field("Explosion_Jitter_Factor");
    if (explosion == objects::kNone || f == 0xFFFFFFFFu) return 1.0f;
    const objects::FieldValue* v = types.value(explosion, f);
    return v ? v->f : 1.0f;  // type constructor 0x367250 default
}

objects::TypeIndex tsw_explosion_type(const objects::GameObjectTypes& types, objects::TypeIndex dummy_type, int32_t pick) {
    if (dummy_type == objects::kNone || pick < 0) return objects::kNone;
    const std::vector<objects::TypeIndex> list = types.get_type_refs(dummy_type, "Death_Explosions");
    return static_cast<size_t>(pick) < list.size() ? list[static_cast<size_t>(pick)] : objects::kNone;
}

int32_t UnsyncedRandom::range(int32_t lo, int32_t hi) {
    if (lo >= hi) return lo;
    s_ ^= s_ >> 12;
    s_ ^= s_ << 25;
    s_ ^= s_ >> 27;
    const uint64_t r = s_ * 2685821657736338717ull;
    const uint64_t span = static_cast<uint64_t>(static_cast<int64_t>(hi) - static_cast<int64_t>(lo)) + 1u;
    return static_cast<int32_t>(static_cast<int64_t>(lo) + static_cast<int64_t>((r >> 11) % span));
}

float UnsyncedRandom::rangef(float lo, float hi) {
    const float u = static_cast<float>(range(0, 32767)) / 32767.0f;
    return lo + (hi - lo) * u;
}

bool CameraShake::start(const ShakeEffect& e, int32_t start_clock, int32_t duration_frames) {
    if (duration_frames <= 0) return false;
    if (trackers_.size() >= kMaxTrackers) {  // #143 (docs/MODS.md "Limits policy"): refused and counted, no running shake dropped
        ++limit_hits_;
        return false;
    }
    trackers_.push_back({e, start_clock, duration_frames});
    return true;
}

CameraShake::Sample CameraShake::evaluate(int32_t clock, const Vec3& right, const Vec3& up) const {
    Sample out;
    for (const Tracker& k : trackers_) {
        const float t = static_cast<float>(clock - k.start) / static_cast<float>(k.duration);
        if (t < 0.0f || t > 1.0f) continue;
        const float s = k.e.frequency * t;
        const float env = shake_ease(t, k.e.ease_in, k.e.ease_out);
        const float dx = noise_fbm(s, k.e.noise_offset, 0.0f) * k.e.x_amplitude * env;
        const float dy = noise_fbm(s, k.e.noise_offset, 100.0f) * k.e.y_amplitude * env;
        const float droll = noise_fbm(s, k.e.noise_offset, 303.1416015625f) * k.e.roll_amplitude * env;
        out.offset = out.offset + right * dx + up * dy;
        out.roll_deg += droll;
    }
    return out;
}

bool cinematic_shake(CameraShake& shake, bool cinematic_active, bool battle_mode, float jitter, float distance, int32_t clock,
                     UnsyncedRandom& rng) {
    if (!battle_mode || !cinematic_active) return false;
    return shake.start(explosion_shake(jitter, distance, rng.range(0, 100)), clock, kCinematicFps);  // #143: false when refused
}

namespace {
void roll_axes(float roll_deg, Vec3& right, Vec3& up) {
    if (roll_deg != 0.0f) {  // about the view axis [M: sign of 0x22d600's roll]
        const float r = roll_deg * (3.14159265358979f / 180.0f);
        const float c = std::cos(r), s = std::sin(r);
        const Vec3 r2 = right * c + up * s;
        up = up * c - right * s;
        right = r2;
    }
}

// Close to vertical, use the last up direction instead of amplifying tiny
// horizontal movements into large turns. On exit keep the nearer of the
// two world-aligned orientations until the next cut.
void unrolled_axes(const Vec3& forward, Vec3 previous_up, Vec3& right, Vec3& up) {
    constexpr float near_vertical = 0.9998f;  // within about one degree
    if (std::abs(forward.z) > near_vertical && tactical::dot(previous_up, previous_up) > 0.0f)
        right = normalized(tactical::cross(forward, previous_up));
    else
        right = normalized(tactical::cross(forward, Vec3{0, 0, 1}));
    if (tactical::dot(right, right) == 0.0f) right = {1, 0, 0};
    up = tactical::cross(right, forward);
    if (tactical::dot(up, previous_up) < 0.0f) {
        right = right * -1.0f;
        up = up * -1.0f;
    }
}
}  // namespace

void camera_axes(const Vec3& eye, const Vec3& look, float roll_deg, Vec3& right, Vec3& up) {
    unrolled_axes(normalized(look - eye), {}, right, up);
    roll_axes(roll_deg, right, up);
}

CinematicPose apply_shake(const Vec3& pos, const Vec3& look, float roll_deg, const CameraShake& shake, int32_t clock,
                          float alpha, Vec3* flyby_up) {
    CinematicPose p;
    p.eye = pos;
    p.look = look;
    p.roll_deg = roll_deg;
    Vec3 right, up;
    const Vec3 d = normalized(look - pos);
    unrolled_axes(d, flyby_up ? *flyby_up : Vec3{}, right, up);
    if (flyby_up) *flyby_up = up;
    roll_axes(roll_deg, right, up);
    if (!shake.empty()) {
        CameraShake::Sample s = shake.evaluate(clock, right, up);
        if (clock > 0 && alpha < 1.0f) {
            const auto previous = shake.evaluate(clock - 1, right, up);
            s.offset = previous.offset * (1.0f - alpha) + s.offset * alpha;
            s.roll_deg = previous.roll_deg * (1.0f - alpha) + s.roll_deg * alpha;
        }
        p.eye = pos + s.offset * 0.1f;
        p.look = pos + d * 1000.0f + s.offset;
        p.roll_deg = roll_deg + s.roll_deg;
        // Keep handheld shake in the shot's frame without feeding it back into the next sample.
        if (flyby_up) {
            const Vec3 forward = normalized(p.look - p.eye);
            right = normalized(tactical::cross(forward, *flyby_up));
            up = tactical::cross(right, forward);
            roll_axes(p.roll_deg, right, up);
        } else {
            camera_axes(p.eye, p.look, p.roll_deg, right, up);
        }
    }
    p.up = up;
    return p;
}

// ---- §11.2 the firing shot ------------------------------------------------------------------------------------------
std::optional<TswShotInputs> tsw_shot_inputs(const TswCue& firing) {
    if (!firing.target_position) return std::nullopt;
    TswShotInputs in;
    in.tsw_position = firing.position;
    in.dummy_position = *firing.target_position;
    in.have_station = firing.station_position.has_value();
    in.station_position = firing.station_position.value_or(Vec3{});
    return in;
}

void TswFiringShot::begin(const TswShotInputs& in, uint32_t fire_frame, int32_t cursor_x, int32_t cursor_y) {
    in_ = in;
    fire_frame_ = fire_frame;
    cursor_x_ = cursor_x;
    cursor_y_ = cursor_y;
    active_ = true;
    last_tsw_ = ObjectFrame{};
    last_tsw_.valid = true;
    last_tsw_.position = in.tsw_position;
    const Vec3 E = in.half_extents;
    using S = ShotKey::Segment;
    eye_.clear();
    look_.clear();
    eye_.push_back({0, S::Spline, true, {2.0f * E.x, -2.0f * E.y, 2.0f * E.z}, 0.5f, 0.0f});                  // P1
    eye_.push_back({kGlideEnd, S::Hold, true, {1.5f * E.x, -1.5f * E.y, 1.5f * E.z}, 0.0f, 0.25f});           // P2
    eye_.push_back({kCut, S::Spline, true, {15.0f * E.x, -5.0f * E.y, 5.0f * E.z}, 0.5f, 0.0f});              // P3
    if (in.have_station) {                                                                                    // P4
        const Vec3 mt = in.station_position - in.dummy_position;
        const float len = std::sqrt(tactical::dot(mt, mt));
        const Vec3 u = normalized(mt);
        eye_.push_back({kLength, S::Spline, false, in.station_position + u * (len + kStationBeyond), 0.5f, 0.0f});
    }
    look_.push_back({0, S::Hold, true, {0.0f, -E.y, 0.15f * E.z}, 0.0f, 0.0f});                               // L1
    look_.push_back({kCut, S::Hold, false, (in.tsw_position + in.dummy_position) * 0.5f, 0.0f, 0.0f});        // L2 = Mid
}

const ObjectFrame& TswFiringShot::frame_of(const ObjectFrame& tsw) {
    if (tsw.valid) last_tsw_ = tsw;
    return last_tsw_;
}

Vec3 TswFiringShot::eye(int32_t c, const ObjectFrame& tsw) { return shot_keys_eye(eye_, look_, c, frame_of(tsw), in_.z_adjust); }
Vec3 TswFiringShot::look(int32_t c, const ObjectFrame& tsw) { return shot_keys_look(look_, c, frame_of(tsw), in_.z_adjust); }

// ---- the key evaluator (0x49c540 eye / 0x49de50 look) ----------------------------------------------------------------
namespace {
KeyAnchors one_anchor(const ObjectFrame& f, float z_adjust) { return KeyAnchors{f, z_adjust, f, z_adjust, f}; }
}  // namespace

Vec3 shot_key_position(const ShotKey& k, const ObjectFrame& f, float z_adjust) { return shot_key_position(k, one_anchor(f, z_adjust)); }

Vec3 shot_key_position(const ShotKey& k, const KeyAnchors& an) {
    if (!k.attached) return k.where;
    if (k.on_hardpoint) return an.hardpoint.apply(k.where);  // #571 0x49d640, hp != -1: B + M' offset, no z adjust
    const ObjectFrame& f = k.on_second ? an.second : an.first;
    const float z_adjust = k.on_second ? an.z_second : an.z_first;
    if (k.translate_only) return f.position + k.where + Vec3{0.0f, 0.0f, z_adjust};  // +0x51: world axes
    return f.apply(k.where) + Vec3{0.0f, 0.0f, z_adjust};  // 0x49d640: + Ranged_Target_Z_Adjust on z
}

namespace {
// The key at or before clock c (the first key before it), and whether c is past the last key.
size_t key_at(std::span<const ShotKey> keys, int32_t c) {
    size_t k = 0;
    while (k + 1 < keys.size() && keys[k + 1].frame <= c) ++k;
    return k;
}

Vec3 segment(std::span<const ShotKey> keys, size_t k, int32_t c, const KeyAnchors& an, bool look) {
    const ShotKey& a = keys[k];
    const ShotKey& b = keys[k + 1];
    const float sigma = static_cast<float>(c - a.frame) / static_cast<float>(b.frame - a.frame);
    const float w = shot_accel(sigma, a.ease_out, b.ease_in);
    const Vec3 pa = shot_key_position(a, an), pb = shot_key_position(b, an);
    switch (a.segment) {
        case ShotKey::Segment::Hold: return pa;
        case ShotKey::Segment::Orbit: return look ? Vec3{} : pa;  // the look has no mode-3 branch; [port] 0x49a610 held
        case ShotKey::Segment::Linear: return pa + (pb - pa) * w;
        case ShotKey::Segment::Spline:
            if (!a.attached && !b.attached) {  // Catmull-Rom Hermite between two world keys (0x499ef0), tangent scale 0.5
                const Vec3 p0 = k > 0 ? shot_key_position(keys[k - 1], an) : pa;
                const Vec3 p3 = k + 2 < keys.size() ? shot_key_position(keys[k + 2], an) : pb;
                const Vec3 m1 = (pb - p0) * 0.5f, m2 = (p3 - pa) * 0.5f;
                const float w2 = w * w, w3 = w2 * w;
                return pa * (2.0f * w3 - 3.0f * w2 + 1.0f) + m1 * (w3 - 2.0f * w2 + w) + pb * (-2.0f * w3 + 3.0f * w2) + m2 * (w3 - w2);
            }
            return pa + (pb - pa) * w;
    }
    return pa;
}
}  // namespace

Vec3 shot_keys_look(std::span<const ShotKey> look, int32_t c, const ObjectFrame& f, float z_adjust) {
    return shot_keys_look(look, c, one_anchor(f, z_adjust));
}

Vec3 shot_keys_look(std::span<const ShotKey> look, int32_t c, const KeyAnchors& an) {
    if (look.empty()) return {};
    if (c < look.front().frame) return shot_key_position(look.front(), an);
    const size_t k = key_at(look, c);
    if (k + 1 >= look.size()) return shot_key_position(look[k], an);  // after the last key: held
    return segment(look, k, c, an, true);
}

Vec3 shot_keys_eye(std::span<const ShotKey> eye, std::span<const ShotKey> look, int32_t c, const ObjectFrame& f,
                   float z_adjust) {
    return shot_keys_eye(eye, look, c, one_anchor(f, z_adjust));
}

Vec3 shot_keys_eye(std::span<const ShotKey> eye, std::span<const ShotKey> look, int32_t c, const KeyAnchors& an) {
    if (eye.empty()) return {};
    if (c < eye.front().frame) return shot_key_position(eye.front(), an);
    const size_t k = key_at(eye, c);
    if (k + 1 < eye.size()) return segment(eye, k, c, an, false);
    const ShotKey& o = eye[k];
    const Vec3 p = shot_key_position(o, an);
    if (o.segment != ShotKey::Segment::Orbit || c <= o.frame || o.period <= 0) return p;  // held
    // 0x49c810: the orbit of the resolved position about world +Z through the look point.
    const Vec3 l = shot_keys_look(look, c, an);
    const Vec3 d = p - l;
    const float s = static_cast<float>((c - o.frame) % o.period) / static_cast<float>(o.period);
    float a = 360.0f * std::clamp(shot_accel(s, o.ease_out, o.ease_in), 0.0f, 1.0f);
    if (o.reverse) a = 360.0f - a;
    const float r = a * (3.14159265358979f / 180.0f);
    const float cs = std::cos(r), sn = std::sin(r);
    return l + Vec3{cs * d.x - sn * d.y, sn * d.x + cs * d.y, d.z};  // 0x4800f0: counter-clockwise about +Z
}

bool TswFiringShot::input_cancels(int32_t mouse_x, int32_t mouse_y, uint32_t width, uint32_t height, bool button_or_wheel) {
    if (button_or_wheel) return true;
    const float dx = static_cast<float>(std::abs(mouse_x - cursor_x_)), dy = static_cast<float>(std::abs(mouse_y - cursor_y_));
    cursor_x_ = mouse_x;  // the baseline follows the cursor before the test
    cursor_y_ = mouse_y;
    return !(dx < static_cast<float>(width) / 20.0f && dy < static_cast<float>(height) / 20.0f);
}

void Letterbox::update(float dt_seconds) {
    if (!(dt_seconds > 0.0f)) return;
    const float step = dt_seconds / kSlideSeconds;
    level_ = level_ < target_ ? std::min(target_, level_ + step) : std::max(target_, level_ - step);
}

}  // namespace alamo::game
