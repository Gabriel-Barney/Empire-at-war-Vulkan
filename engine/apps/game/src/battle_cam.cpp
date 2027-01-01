// The tactical battle-cam controller (battle_cam.hpp; docs/re/BATTLE_CAM.md).
#include "alamo/game/battle_cam.hpp"

#include "alamo/core/ascii.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace alamo::game {

using tactical::Vec3;

namespace {
constexpr float kDegToRad = 3.14159265358979f / 180.0f;
constexpr int32_t kViews = 8;                 // 0x2cbd00: +0x354 wraps after 7
constexpr float kViewPitchLimit = 80.0f;      // 0x2cc3e0: pitch clamped to +-80
constexpr float kViewMouseScale = 0.25f;      // 0x2cc3e0: degrees per pixel of the dominant axis
constexpr float kViewSmoothing = 0.9f;        // 0x4a6790: +0x270
constexpr float kViewZoomStep = 25.0f;        // 0x4ac520: world units per wheel notch
constexpr int32_t kClashHoldFrames = 45;      // 0x4a4ac0: the second eye key's frame
constexpr int32_t kClashOrbitFrames = 600;    // 0x4a4ac0: +0x4c of the orbit key

float avg(const Vec3& e) { return (e.x + e.y + e.z) / 3.0f; }
float length(const Vec3& e) { return std::sqrt(tactical::dot(e, e)); }
}  // namespace

float cinematic_view_yaw(int32_t view) {
    const int32_t v = ((view % kViews) + kViews) % kViews;
    return static_cast<float>((360 - 45 * v) % 360);
}

float cinematic_view_pitch(bool space) { return space ? 30.0f : 45.0f; }

float cinematic_view_distance(const Vec3& half_extents, float zoom) {
    const float r = avg(half_extents) * 3.0f;  // +0x1a4
    const float e = length(half_extents);
    return std::clamp(zoom * r, 3.0f * e, 10.0f * e);
}

Vec3 cinematic_view_offset(float yaw_deg, float pitch_deg, float distance) {
    const float y = yaw_deg * kDegToRad, p = pitch_deg * kDegToRad;
    const float h = distance * std::cos(p);
    return {-h * std::sin(y), h * std::cos(y), distance * std::sin(p)};
}

BattleCamShot cinematic_view_shot(uint32_t target, const Vec3& half_extents, float yaw_deg, float pitch_deg, float zoom) {
    BattleCamShot s;
    s.target = target;
    s.smoothing = kViewSmoothing;
    s.handheld = true;
    ShotKey eye;
    eye.frame = 0;
    eye.segment = ShotKey::Segment::Linear;
    eye.attached = true;
    eye.where = cinematic_view_offset(yaw_deg, pitch_deg, cinematic_view_distance(half_extents, zoom));
    s.eye.push_back(eye);
    ShotKey look;
    look.segment = ShotKey::Segment::Linear;
    look.attached = true;
    s.look.push_back(look);
    return s;
}

Vec3 terrain_clamped_eye(const Vec3& eye, const std::function<float(float x, float y)>& ground) {
    constexpr float kStep = 15.0f, kOver = 15.0f;  // 0x49cd00: the grid step and the height over the ground
    if (!ground) return eye;
    float h = ground(eye.x, eye.y);
    for (int i = -1; i <= 1; ++i)
        for (int j = -1; j <= 1; ++j) h = std::max(h, ground(eye.x + kStep * static_cast<float>(i), eye.y + kStep * static_cast<float>(j)));
    return {eye.x, eye.y, std::max(eye.z, h + kOver)};
}

float hero_clash_radius(const Vec3& half_extents, bool space) {
    const float r = avg(half_extents) * 7.5f;
    const float lo = space ? 250.0f : 125.0f, hi = space ? 1000.0f : 500.0f;
    return r < lo ? lo : std::min(r, hi);
}

BattleCamShot hero_clash_shot(uint32_t hero, uint64_t clash, const Vec3& half_extents, bool space, bool reverse) {
    BattleCamShot s;
    s.target = hero;
    s.clash = clash;
    s.handheld = true;
    const float R = hero_clash_radius(half_extents, space);
    const Vec3 at{0.0f, R, 0.67f * R};
    ShotKey a;
    a.frame = 0;
    a.segment = ShotKey::Segment::Hold;
    a.attached = true;
    a.where = at;
    s.eye.push_back(a);
    ShotKey b = a;
    b.frame = kClashHoldFrames;
    b.segment = ShotKey::Segment::Orbit;
    b.period = kClashOrbitFrames;
    b.reverse = reverse;
    s.eye.push_back(b);
    ShotKey look;
    look.segment = ShotKey::Segment::Hold;
    look.attached = true;
    s.look.push_back(look);
    return s;
}

bool bombing_run_shot(const BombingRunView& v, UnsyncedRandom& rng, BattleCamShot& out) {
    if (!(v.speed > 0.0f)) return false;
    constexpr int32_t fps = kCinematicFps;
    const Vec3 d = v.target_at - v.bomber_at;
    const float dist = std::sqrt(tactical::dot(d, d));
    const auto n = static_cast<int32_t>((dist - v.range) / v.speed);
    (void)rng.range(0, 1);  // 0x1ffb40(0x140a2ab18, 0, 1): both outcomes build the same keys
    BattleCamShot s;
    s.target = v.bomber;
    s.second = v.target;
    s.bombing_run = true;
    s.engine_loop = false;
    s.look_filter = false;  // #671 +0x1bd = 0
    s.smoothing = 0.0f;
    ShotKey chase;
    chase.segment = ShotKey::Segment::Linear;
    chase.attached = true;
    chase.where = Vec3{15.0f, 60.0f, 30.0f};
    chase.frame = 0;
    s.eye.push_back(chase);
    chase.frame = n - 30;
    s.eye.push_back(chase);
    ShotKey orbit;
    orbit.frame = n;
    orbit.segment = ShotKey::Segment::Orbit;
    orbit.attached = true;
    orbit.on_second = true;
    orbit.where = Vec3{300.0f, 300.0f, 250.0f};
    orbit.period = 600;
    orbit.reverse = true;
    s.eye.push_back(orbit);
    // 0x499c60 inserts by frame: a run already in range (n < 30) puts the second chase key first.
    std::stable_sort(s.eye.begin(), s.eye.end(), [](const ShotKey& a, const ShotKey& b) { return a.frame < b.frame; });
    ShotKey look;
    look.frame = n - 30;
    look.segment = ShotKey::Segment::Linear;
    look.where = v.target_at;
    s.look.push_back(look);
    const auto travel = static_cast<float>(static_cast<int32_t>(dist / v.speed));
    s.length = static_cast<int32_t>(static_cast<float>(fps) * (600.0f / static_cast<float>(fps) + travel));
    out = std::move(s);
    return true;
}

void BattleCam::start(State s, BattleCamShot shot) {
    state_ = s;
    shot_ = std::move(shot);
    flyby_anchors_ = {};
    fov_.clear_keys();  // #571 0x4a7a90: every shot start clears the FOV keys, not the zoom trigger
    if (!shot_.fov_keys.empty()) fov_.set_keys(shot_.fov_keys);  // #572 a glory file's
    if (shot_.zoom) fov_.arm(*shot_.zoom);
    if (shot_.smoothing) smoothing_ = *shot_.smoothing;
    if (shot_.look_filter) look_filter_ = *shot_.look_filter;  // #671 +0x1bd
    if (shot_.interesting) {
        on_interesting_ = true;
        terrain_clamp_ = true;
    }  // 0x4a53f0 step 2: +0x315 = 1 for every generated shot (sticky)
    if (shot_.terrain_clamp) terrain_clamp_ = *shot_.terrain_clamp;  // #572 the glory shot clears it (also sticky)
    last_clock_ = 0;
    ++serial_;
    smooth_clock_ = -1;
}

bool BattleCam::resolve_anchors(KeyAnchors& anchors, bool flyby) {
    // [port] #1628 tier 1: the drawn snapshot can lose a ship before the next
    // tactical tick ends the shot. Keep its last transform as the keys advance.
    if (flyby) {
        if (!anchors.first.valid) {
            anchors.first = flyby_anchors_.first;
            anchors.z_first = flyby_anchors_.z_first;
            anchors.hardpoint = flyby_anchors_.hardpoint;
        }
        if (!anchors.second.valid) {
            anchors.second = flyby_anchors_.second;
            anchors.z_second = flyby_anchors_.z_second;
        }
        flyby_anchors_ = anchors;
    }
    if (!anchors.first.valid) return false;
    // [port] #570 tier 1: a missing second anchor falls back to the framed object.
    if (!anchors.second.valid) {
        anchors.second = anchors.first;
        anchors.z_second = anchors.z_first;
    }
    return true;
}

void BattleCam::death_glory(std::optional<BattleCamShot> shot) {
    stop();  // 0x2cbb80: the running shot stops first, so a file that fails leaves the cam stopped
    terrain_clamp_ = false;  // 0x4a3b40 sets +0x315 = 0 first, even when the file then fails
    if (shot) start(State::Movie, std::move(*shot));
}

void BattleCam::stop() {
    state_ = State::None;
    smoothing_ = 0.0f;  // End_Cinematic_Mode
    look_filter_ = false;  // End_Cinematic_Mode 0x49b5c0: +0x1bc and +0x1bd
    filter_.clear();
    filter_serial_ = 0;
    fov_.clear();  // #571 End_Cinematic_Mode 0x49b5c0: the FOV keys and the zoom trigger
    on_interesting_ = false;
    view_ = 0;
    held_ = false;
    shot_ = {};
    smooth_clock_ = -1;
    has_cursor_ = false;
}

bool BattleCam::open_view(const BattleCamGates& g, const BattleCamPicks& p) {
    yaw_ = cinematic_view_yaw(view_);
    pitch_ = cinematic_view_pitch(g.space);
    uint32_t id = 0;
    if (!p.view || !p.view(0, id, view_extents_)) return false;
    start(State::View, cinematic_view_shot(id, view_extents_, yaw_, pitch_, zoom_));
    terrain_clamp_ = true;  // +0x315 = 1 (sticky)
    return true;
}

bool BattleCam::key_down(Key k, const BattleCamGates& g, const BattleCamPicks& p) {
    switch (k) {
        case Key::Tether: return false;  // slot 0x4d: Camera Tether (the host's tether key)
        case Key::MovieMode:
            if (state_ == State::Movie) {
                held_ = true;  // +0x317: an expiring shot is kept while the key is held
                return true;
            }
            return false;
        case Key::CinematicView:
            if (!g.in_game_cinematics) return true;  // swallowed
            if (state_ == State::View) {
                view_ = (view_ + 1) % kViews;
                // [port] a view that cannot be framed (the selection emptied) stops the cam; retail leaves the state
                // to be cleared by the next key (+0x34a = 0).
                if (!open_view(g, p)) stop();
                return true;
            }
            view_ = 0;
            open_view(g, p);  // outside state 2: view 0; nothing to frame = nothing changes
            return true;
        case Key::Escape:
        case Key::Control:
        case Key::Other: break;
    }
    if (state_ == State::View && view_ != 0) {  // a view above 0: any key but Ctrl stops the cam
        if (k != Key::Control) stop();
        return true;
    }
    if (state_ != State::None && k == Key::Escape) {
        stop();
        return true;
    }
    return false;
}

bool BattleCam::movie_key_up(const BattleCamGates& g, const BattleCamPicks& p) {
    held_ = false;
    if (!g.combat_cinematic || g.controls_locked) return false;
    if (state_ == State::Movie)  // 0x2cda20: the next clash (never the same one), then another interesting object;
        return g.in_game_cinematics && chain(p);  // none = the shot runs on
    if (state_ == State::View) {
        stop();
        return true;
    }
    toggle(g, p);
    return active();
}

void BattleCam::toggle(const BattleCamGates& g, const BattleCamPicks& p) {
    if (active()) {
        stop();
        return;
    }
    stop();
    // [port] the per-frame update needs In_Game_Cinematics (0x2cd870), so without it no shot starts.
    BattleCamShot s;
    if (!g.in_game_cinematics) return;
    if (p.clash && p.clash(0, s)) start(State::Movie, std::move(s));
    else if (p.bombing_run && p.bombing_run(s)) start(State::Movie, std::move(s));  // #563 0x49f370
    else if (p.interesting && p.interesting(true, s)) start(State::Movie, std::move(s));  // #568 0x2cd930(ctrl, 1)
}

void BattleCam::mouse(int32_t x, int32_t y, uint32_t width, uint32_t height, bool button, float wheel, const BattleCamPicks& p) {
    const bool button_or_wheel = button || wheel != 0.0f;
    if (!active()) return;
    const int32_t dx = has_cursor_ ? x - cursor_x_ : 0, dy = has_cursor_ ? y - cursor_y_ : 0;
    cursor_x_ = x;
    cursor_y_ = y;
    has_cursor_ = true;
    if (state_ == State::Movie) {
        const bool small = static_cast<float>(std::abs(dx)) < static_cast<float>(width) / 20.0f &&
                           static_cast<float>(std::abs(dy)) < static_cast<float>(height) / 20.0f;
        if (button_or_wheel || !small) stop();
        return;
    }
    // Cinematic View: buttons do nothing; the wheel zooms (0x4ac520) from 3 avg(E) x zoom, the shown distance unclamped.
    // [port] With the object gone the factor is kept (retail clamps to [0, d]); the next step stops the cam anyway.
    uint32_t id = 0;
    if (wheel != 0.0f && p.view && p.view(shot_.target, id, view_extents_)) {
        const float base = 3.0f * avg(view_extents_), e = length(view_extents_);
        if (base > 0.0f) {
            zoom_ = std::clamp(base * zoom_ - kViewZoomStep * wheel, 3.0f * e, 10.0f * e) / base;
            shot_.eye = cinematic_view_shot(id, view_extents_, yaw_, pitch_, zoom_).eye;
        }
    }
    if (dx == 0 && dy == 0) return;
    if (std::abs(dy) > std::abs(dx)) {
        pitch_ = std::clamp(pitch_ + static_cast<float>(dy) * kViewMouseScale, -kViewPitchLimit, kViewPitchLimit);
    } else {
        yaw_ = std::fmod(yaw_ - static_cast<float>(dx) * kViewMouseScale, 360.0f);
        if (yaw_ < 0.0f) yaw_ += 360.0f;
    }
    (void)rebuild_view_eye(p);
}

bool BattleCam::rebuild_view_eye(const BattleCamPicks& p) {
    uint32_t id = 0;  // 0x4ac830: the eye key rebuilt; the shot clock and the smoothing run on
    if (!p.view || !p.view(shot_.target, id, view_extents_)) return false;
    shot_.eye = cinematic_view_shot(id, view_extents_, yaw_, pitch_, zoom_).eye;
    return true;
}

void BattleCam::clash_ended(const BattleCamPicks& p) {
    if (state_ != State::Movie || shot_.clash == 0) return;
    if (!chain(p)) stop();
}

void BattleCam::bombing_run_ended(const BattleCamPicks& p) {
    if (state_ != State::Movie || !shot_.bombing_run) return;
    if (!chain(p)) stop();
}

bool BattleCam::chain(const BattleCamPicks& p) {
    BattleCamShot s;
    if (p.clash && p.clash(shot_.clash, s)) {
        start(State::Movie, std::move(s));
        return true;
    }
    if (p.bombing_run && p.bombing_run(s)) {  // #563 0x49f370
        start(State::Movie, std::move(s));
        return true;
    }
    if (on_interesting_ && p.interesting && p.interesting(false, s)) {  // only once on an interesting object (+0x360)
        start(State::Movie, std::move(s));
        return true;
    }
    return false;
}

int32_t BattleCam::tick(int32_t clock, bool tab_held, const BattleCamPicks& p) {
    if (!active() || shot_.length <= 0 || clock < shot_.length) return last_clock_ = clock;
    if (state_ != State::Movie) {
        stop();
        return 0;
    }
    shot_.bombing_run = false;  // #563 0x4aaf00: the expiry clears +0x32c, the run no longer ends the shot
    if (held_ || tab_held) return last_clock_;  // frozen on the last frame
    if (!chain(p)) stop();
    return 0;
}

float BattleCam::shot_fov(int32_t clock, float base_deg, std::optional<float> target_radius, float distance, float alpha) {
    const int32_t remaining = shot_.length > 0 ? shot_.length - clock : 0;  // 0x4ad2e0 [port: 0 with no timer]
    const float current = fov_.step(clock, remaining, base_deg, target_radius, distance);
    if (clock <= 0 || alpha >= 1.0f) return current;
    return std::lerp(fov_keys_value(fov_.keys(), clock - 1, base_deg), current, alpha);
}

float fov_keys_value(std::span<const FovKey> keys, int32_t frame, float before) {
    if (keys.empty() || frame < keys.front().frame) return before;  // 0x49c40b..0x49c4ec
    size_t k = 0;
    while (k + 1 < keys.size() && keys[k + 1].frame <= frame) ++k;
    if (k + 1 >= keys.size()) return keys[k].degrees;
    const FovKey& a = keys[k];
    const FovKey& b = keys[k + 1];
    if (a.hold) return a.degrees;
    const float t = static_cast<float>(frame - a.frame) / static_cast<float>(b.frame - a.frame);
    return a.degrees + shot_accel(t, a.ease_out, b.ease_in) * (b.degrees - a.degrees);
}

float ShotFov::step(int32_t frame, int32_t remaining, float base_deg, std::optional<float> target_radius, float distance) {
    if (!keys_.empty()) return fov_keys_value(keys_, frame, base_deg);
    if (trigger_.mode == 0 || trigger_.earliest == 0 || remaining < kMinFramesLeft || frame <= trigger_.earliest ||
        trigger_.target == 0 || !target_radius)
        return base_deg;
    // fit = 2 atan(R / D) in degrees. [port] atan2 keeps D = 0 finite (retail divides).
    const float fit = 2.0f * std::atan2(*target_radius, distance) / kDegToRad;
    if (std::fabs(base_deg - fit) <= kFitTolerance) return base_deg;  // kept armed: re-tried next frame
    const float t = std::clamp(fit, kMinFov, kMaxFov);
    const auto add = [this](int32_t f, float deg) { keys_.push_back(FovKey{f, deg, false, kEase, kEase}); };
    add(frame + 1, base_deg);
    if (trigger_.mode == 2) {
        const float mid = base_deg + kMidShare * (t - base_deg);
        add(frame + 7, mid);
        add(frame + 22, mid);
        add(frame + 28, t);
    } else {
        add(frame + 7, t);
    }
    trigger_ = {};  // +0x320 = 0, +0x324 = -1, +0x328 = 0
    return base_deg;
}

Vec3 BattleCam::filter_look(const Vec3& look, int32_t clock, float alpha) {
    if (filter_serial_ != serial_) {
        filter_.seed(look);
        filter_serial_ = serial_;
    }
    return filter_.step(clock, look, !look_filter_, alpha);
}

void LookFilter::seed(const Vec3& p, int32_t fps) {
    fps_ = fps;
    const auto n = static_cast<size_t>(std::max(fps + 1, 1));  // +0x1d8 = FPS + 1
    h_.assign(n, p);
    s_.assign(n, p);
    v_.assign(n, Vec3{});
    a_.assign(n, Vec3{});
    w_.resize(n);
    c_.resize(n);
    for (size_t i = 0; i < n; ++i) {
        w_[i] = static_cast<float>(i) / static_cast<float>(n) + 1.0f;
        c_[i] = i == 0 ? w_[i] : c_[i - 1] + w_[i];
    }
    last_ = 0;
    previous_ = out_ = p;
    on_ = true;
}

Vec3 LookFilter::step(int32_t frame, const Vec3& look, bool raw, float alpha) {
    if (!on_) return look;
    // #1608: update the history once per simulation frame. Draws between ticks, including
    // the audio listener's repeat query, only sample the two filtered positions.
    const auto sample = [&] { return raw ? look : previous_ * (1.0f - alpha) + out_ * alpha; };
    if (frame <= last_) return sample();
    previous_ = out_;
    last_ = frame;
    const float fps = static_cast<float>(fps_);
    const auto avg_n = static_cast<int32_t>(fps * kAverageSeconds);
    const auto lag = static_cast<int32_t>(fps * kLagSeconds);
    Vec3 avg = look;
    if (avg_n != 0) {
        for (int32_t i = 0; i + 1 < avg_n && static_cast<size_t>(i) < h_.size(); ++i) avg = avg + h_[static_cast<size_t>(i)];
        avg = avg * (1.0f / static_cast<float>(avg_n));
    }
    const auto push = [](std::vector<Vec3>& q, const Vec3& v) {
        if (!q.empty()) q.pop_back();
        q.insert(q.begin(), v);
    };
    push(h_, look);
    push(s_, avg);
    push(v_, s_.size() > 1 ? s_[0] - s_[1] : Vec3{});
    push(a_, v_.size() > 1 ? v_[0] - v_[1] : Vec3{});
    Vec3 sv{}, sa{};
    const auto l = static_cast<size_t>(std::max(lag, 0));
    for (size_t i = 0; i < l && i < w_.size() && i < v_.size(); ++i) {
        sv = sv + v_[i] * w_[i];
        sa = sa + a_[i] * w_[i];
    }
    const float c = l > 0 && l <= c_.size() ? 1.0f / c_[l - 1] : 0.0f;
    const float k = kAverageSeconds / 2.0f + kLagSeconds;
    const Vec3 base = l < s_.size() ? s_[l] : s_.back();
    out_ = base + sv * (c * k * fps) + sa * c;
    return sample();
}

Vec3 BattleCam::smooth_eye(const Vec3& keyed, float clock, bool flyby) {
    if (smoothing_ <= 0.0f || smooth_clock_ < 0 || clock <= 0) {
        smooth_clock_ = clock;
        smooth_eye_ = last_key_ = keyed;
        return keyed;
    }
    if (clock > smooth_clock_) {  // one step per shot frame since the last one
        const float frames = clock - smooth_clock_;
        if (flyby && smoothing_ < 1.0f) {
            // Integrate the exponential filter along the moving key. Treating the latest
            // point as stationary for the whole interval gives slower displays less lag.
            const double exponent = std::log(static_cast<double>(smoothing_)) * frames;
            const double change = std::expm1(exponent);
            smooth_eye_ = smooth_eye_ + (last_key_ - smooth_eye_) * static_cast<float>(-change)
                         + (keyed - last_key_) * static_cast<float>(1.0 - change / exponent);
        } else {
            const float f = std::pow(smoothing_, frames);
            smooth_eye_ = smooth_eye_ * f + keyed * (1.0f - f);
        }
        last_key_ = keyed;
        smooth_clock_ = clock;
    }
    return smooth_eye_;
}


// ---- #568 the interesting-object shot --------------------------------------------------------------------------------
std::vector<size_t> saliency_rank(std::span<const SaliencyFeatures> features, const SaliencyWeights& w) {
    constexpr size_t kCols = 7;
    const size_t n = features.size();
    std::vector<size_t> order(n);
    for (size_t i = 0; i < n; ++i) order[i] = i;
    if (n == 0) return order;
    const auto get = [](const SaliencyFeatures& f, size_t k) {
        const float v[kCols] = {f.size, f.power, f.x, f.y, f.health, f.targets, f.speed};
        return v[k];
    };
    std::vector<float> col(n * kCols);
    for (size_t k = 0; k < kCols; ++k) {
        float lo = get(features[0], k), hi = lo, sum = 0.0f;
        for (const SaliencyFeatures& f : features) {
            lo = std::min(lo, get(f, k));
            hi = std::max(hi, get(f, k));
            sum += get(f, k);
        }
        const float range = hi > lo ? hi - lo : 1.0f;  // a zero range divides by 1
        const float mean = sum / static_cast<float>(n);
        for (size_t i = 0; i < n; ++i) {
            const float v = get(features[i], k);
            float x = (v - lo) / range;
            if (k == 2 || k == 3) x = 1.0f - std::fabs(v - mean) / range;  // x, y: near the centre of the action
            else if (k == 4) x = 1.0f - x;                                  // health: lower is more salient
            col[i * kCols + k] = x;
        }
    }
    const float weight[kCols] = {w.size, w.power, w.x, w.y, w.health, w.targets, w.speed};
    std::vector<float> score(n, 0.0f);
    for (size_t k = 0; k < kCols; ++k) {
        float lo = col[k], hi = lo;
        for (size_t i = 0; i < n; ++i) {
            lo = std::min(lo, col[i * kCols + k]);
            hi = std::max(hi, col[i * kCols + k]);
        }
        const float spread = hi - lo;  // pass 3: a column whose values are all alike counts for nothing
        for (size_t i = 0; i < n; ++i) score[i] += weight[k] * col[i * kCols + k] * spread;
    }
    std::stable_sort(order.begin(), order.end(), [&score](size_t a, size_t b) { return score[a] > score[b]; });
    return order;
}

bool interesting_pick(InterestingState& s, bool first, const InterestingWorld& w, UnsyncedRandom& rng) {
    s.hardpoint = -1;  // #571 +0x378, set at the top of 0x2cd0d0
    if (first && !w.selection.empty()) {  // 0x2cd930: a random selected object, no filter; +0x368 untouched
        const uint32_t id = w.selection[static_cast<size_t>(rng.range(0, static_cast<int32_t>(w.selection.size()) - 1))];
        s.current = id;
        s.type = w.type_of ? w.type_of(id) : -1;
        return true;
    }
    const uint32_t previous = s.current;  // validation can clear the id of the outgoing shot
    // Step A: validate the current object through the stored id (only this step writes it).
    if (s.current == 0) {
        s.stored = 0;
    } else {
        if (s.stored == 0) s.stored = s.current;
        if (s.stored != s.current || !w.type_of || w.type_of(s.stored) < 0) {
            s.current = 0;
            s.stored = 0;
        }
    }
    // Step B: the current object's target, chance 2/3.
    if (s.current != 0 && (!w.may_follow || w.may_follow(s.current)) && rng.range(0, 2) > 0)
        if (const uint32_t t = w.target ? w.target(s.current) : 0; t != 0) {
            s.current = t;
            s.type = w.type_of ? w.type_of(t) : -1;
            return true;
        }
    // Steps C - E: the ranked candidates.
    const size_t n = w.candidate_ids.size();
    if (n == 0 || w.candidate_types.size() != n || w.candidate_features.size() != n) return false;
    const std::vector<size_t> ranked = saliency_rank(w.candidate_features, w.weights);
    const int32_t k = static_cast<int32_t>(std::min<size_t>(n - 1, 10));
    // #1846: with a fleet of one type every random try can fail. In the menu, let another
    // ship take the fallback shot instead of restarting the same flyby on the same ship.
    size_t pick = w.demo && n > 1 && w.candidate_ids[ranked[0]] == previous ? ranked[1] : ranked[0];
    for (int32_t i = 0; i < k; ++i) {
        const size_t c = ranked[static_cast<size_t>(rng.range(0, k))];
        if (w.candidate_ids[c] != s.current && w.candidate_types[c] != s.type) {
            pick = c;
            break;
        }
    }
    s.current = w.candidate_ids[pick];
    s.type = w.candidate_types[pick];
    // #571 0x2cd752..0x2cd7e6: the hardpoint draw, 3/4 of the time; n tries with replacement, the first ready one.
    if (rng.range(0, 3) > 0 && w.hardpoint_count && w.hardpoint_ready)
        if (const uint32_t hn = w.hardpoint_count(s.current); hn > 0)
            for (uint32_t i = 0; i < hn; ++i) {
                const int32_t hp = rng.range(0, static_cast<int32_t>(hn) - 1);
                if (w.hardpoint_ready(s.current, static_cast<uint32_t>(hp))) {
                    s.hardpoint = hp;
                    break;
                }
            }
    return true;
}

namespace {
float smoothstep01(float t) { return t * t * (3.0f - 2.0f * t); }
float size_fraction(const Vec3& e) { return smoothstep01(std::clamp((length(e) - 30.0f) / 470.0f, 0.0f, 1.0f)); }
ShotKey key(int32_t frame, ShotKey::Segment seg, bool attached, Vec3 where, float ease_out = 0.0f, float ease_in = 0.0f) {
    ShotKey k;
    k.frame = frame;
    k.segment = seg;
    k.attached = attached;
    k.where = where;
    k.ease_out = ease_out;
    k.ease_in = ease_in;
    return k;
}
}  // namespace

BattleCamShot static_shot(const InterestingObject& o, bool space, UnsyncedRandom& rng) {
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    const float psi = rng.rangef(0.0f, 360.0f) * kDegToRad;
    float phi = rng.rangef(20.0f, 45.0f);
    if (space && rng.range(0, 1) != 0) phi = -phi;
    phi *= kDegToRad;
    const float e = length(o.half_extents);
    const float d = rng.rangef(2.0f * e, 4.0f * e);
    const Vec3 c = o.frame.position;  // the ObjBox centre [M: the object's position]
    s.look.push_back(key(0, ShotKey::Segment::Hold, false, c));
    s.eye.push_back(key(0, ShotKey::Segment::Hold, false,
                        c + Vec3{d * std::cos(phi) * std::cos(psi), d * std::cos(phi) * std::sin(psi), d * std::sin(phi)}));
    s.length = 60;
    s.handheld = true;
    s.handheld_frames = 60;
    return s;
}

BattleCamShot orbit_shot(const InterestingObject& o, UnsyncedRandom& rng) {
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    const float t = size_fraction(o.half_extents);
    float r = 2.0f * length(o.half_extents);
    if (rng.range(0, 1) == 1) r = -r;
    ShotKey eye = key(0, ShotKey::Segment::Orbit, true, {r, 0.0f, 1.25f * o.half_extents.z}, 0.25f);
    eye.translate_only = true;
    eye.period = 600;
    eye.reverse = rng.range(0, 1) == 1;
    s.eye.push_back(eye);
    ShotKey look = key(0, ShotKey::Segment::Hold, true, {});
    look.translate_only = true;
    s.look.push_back(look);
    s.length = 90 + static_cast<int32_t>(180.0f * t);
    s.smoothing = 0.9f;
    return s;
}

bool fly_past_shot(const InterestingObject& o, bool space, UnsyncedRandom& rng, BattleCamShot& out) {
    if (!o.model) return false;
    const Vec3 e = o.half_extents;
    const float t = size_fraction(e);
    const float sgn = rng.range(0, 1) != 0 ? -1.0f : 1.0f;
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    s.smoothing = 0.9f;
    s.look_filter = true;  // #671 +0x1bd = 1
    // 0x4a1c90 [H]: retail's _stricmp on the type name (docs/re/BATTLE_CAM.md "The three ported templates").
    const bool frigate = ascii_iequals(o.type_name, "Nebulon_B_Frigate") || ascii_iequals(o.type_name, "Alliance_Assault_Frigate");
    if (rng.range(0, 1) == 0 && space && !frigate) {  // A: under the hull, along +Y
        const int32_t T = static_cast<int32_t>((t + 1.0f) * 8.0f * static_cast<float>(kCinematicFps));
        s.eye.push_back(key(0, ShotKey::Segment::Spline, true, {0.0f, -0.6f * e.y, -e.z}, 0.1f));
        s.eye.push_back(key(T, ShotKey::Segment::Spline, true, {0.0f, 3.0f * e.y, -1.5f * e.z}));
        s.look.push_back(key(0, ShotKey::Segment::Hold, true, {0.0f, -6.0f * e.y, 0.0f}));
        s.length = T;
    } else {  // B: across the top front, along the start's axes
        const int32_t T = static_cast<int32_t>((4.0f * t + 3.0f) * static_cast<float>(kCinematicFps));
        const ObjectFrame& f = o.frame;
        const auto rot = [&f](const Vec3& v) { return f.axis[0] * v.x + f.axis[1] * v.y + f.axis[2] * v.z; };
        ShotKey a = key(0, ShotKey::Segment::Spline, true, rot({2.0f * e.x, 2.0f * sgn * e.y, 2.0f * e.z}), 0.25f);
        a.translate_only = true;
        ShotKey b = key(T, ShotKey::Segment::Spline, true, rot({2.0f * e.x, -2.0f * sgn * e.y, 2.0f * e.z}), 0.0f, 0.25f);
        b.translate_only = true;
        s.eye.push_back(a);
        s.eye.push_back(b);
        s.look.push_back(key(0, ShotKey::Segment::Hold, true, {}, 0.0f, 0.25f));
        s.length = T;
    }
    out = std::move(s);
    return true;
}

BattleCamShot structure_shot(const InterestingObject& o, UnsyncedRandom& rng) {
    const Vec3 e = o.half_extents;
    const int32_t n = rng.range(60, 90);
    const float sx = rng.range(0, 1) == 0 ? 1.0f : -1.0f;
    const float sy = rng.range(0, 1) == 0 ? 1.0f : -1.0f;
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    s.look.push_back(key(0, ShotKey::Segment::Spline, true, {}, 0.25f));
    int32_t count = 1;
    if (o.combat_target.id != 0) {  // any target: the look turns to it at n
        ShotKey t = key(n, ShotKey::Segment::Spline, true, {}, 0.25f);
        t.on_second = true;
        s.look.push_back(t);
        s.second = o.combat_target.id;
        count = 2;
    }
    s.eye.push_back(key(0, ShotKey::Segment::Spline, true, {sx * e.x, sy * e.y, 2.0f * e.z}, 0.25f, 0.25f));
    s.eye.push_back(key(n, ShotKey::Segment::Spline, true, {2.0f * sx * e.x, 2.0f * sy * e.y, 3.0f * e.z}, 0.25f, 0.25f));
    s.length = count * n;
    return s;
}

namespace {
float yaw_degrees(const ObjectFrame& f) { return std::atan2(f.axis[0].y, f.axis[0].x) / kDegToRad; }  // +0x8c
// 0x20af60(a, b, 80): the wrapped yaw difference is within the limit (a similar heading).
bool similar_heading(float a_deg, float b_deg, float limit) {
    float d = a_deg - b_deg;
    while (d > 180.0f) d -= 360.0f;
    while (d <= -180.0f) d += 360.0f;
    return std::fabs(d) <= limit;
}
}  // namespace

bool attack_run_shot(const InterestingObject& o, UnsyncedRandom& rng, BattleCamShot& out) {
    const Vec3 e = o.half_extents;
    const float m = std::max(e.x, e.z);
    const int32_t t = rng.range(90, 120);
    const float y1 = static_cast<float>(rng.range(5, 10)) * e.y;
    const float y2 = -static_cast<float>(rng.range(5, 10)) * e.y;
    float sin_a[3], cos_a[3];
    for (int k = 0; k < 3; ++k) {  // retail bug: the degrees are converted to radians twice, so a_k is 0..6.3 degrees
        const float a = static_cast<float>(rng.range(0, 360)) * kDegToRad * kDegToRad;
        sin_a[k] = std::sin(a);
        cos_a[k] = std::cos(a);
    }
    const int32_t z_scale = rng.range(1, 7), x_scale = rng.range(1, 7);
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    s.eye.push_back(key(0, ShotKey::Segment::Spline, true,
                        {static_cast<float>(x_scale) * m * sin_a[0], y1, static_cast<float>(z_scale) * m * cos_a[0]}, 0.25f));
    s.look.push_back(key(0, ShotKey::Segment::Spline, true, {}, 0.25f));
    // [port] A FLEET target's member draw (0x3965f0) is not made: tactical targets are never fleets.
    const InterestingTarget& tgt = o.combat_target;
    if (tgt.id == 0 || !tgt.model) return false;
    Vec3 to_target = tgt.frame.position - o.frame.position;
    to_target.z = 0.0f;
    if (const float len = std::sqrt(dot(to_target, to_target)); len > 0.0f) to_target = to_target * (1.0f / len);
    const float yaw = yaw_degrees(o.frame);
    if (similar_heading(yaw, yaw_degrees(tgt.frame), 80.0f)) return false;
    const float nose_x = std::cos(yaw * kDegToRad), nose_y = std::sin(yaw * kDegToRad);
    if (nose_x * to_target.x + nose_y * to_target.y < std::cos(30.0f * kDegToRad)) return false;  // the nose cone
    s.eye.push_back(key(t, ShotKey::Segment::Spline, true, {sin_a[1] * e.x, (y1 + y2) * 0.5f, cos_a[1] * e.z}));
    ShotKey onto_eye = key(2 * t, ShotKey::Segment::Spline, true,
                           {0.0f, -1.5f * tgt.half_extents.y, 2.0f * tgt.half_extents.z}, 0.0f, 0.5f);
    onto_eye.on_second = true;
    s.eye.push_back(onto_eye);
    ShotKey onto_look = key(2 * t, ShotKey::Segment::Spline, true, {}, 0.0f, 0.25f);
    onto_look.on_second = true;
    s.look.push_back(onto_look);
    s.second = tgt.id;
    s.length = 2 * t;
    s.handheld = true;
    s.handheld_frames = 2 * t;
    s.smoothing = 0.9f;
    s.look_filter = true;  // #671 +0x1bd = 1
    out = std::move(s);
    return true;
}

BattleCamShot fighter_chase_shot(const InterestingObject& o, UnsyncedRandom& rng) {
    const float e = length(o.half_extents);  // [port] retail's ModelBox (the TEAM box without a model); one box here
    const int32_t deg = rng.range(0, 1) == 0 ? rng.range(135, 225) : rng.range(-45, 45);
    const float c = std::cos(static_cast<float>(deg) * kDegToRad), sn = std::sin(static_cast<float>(deg) * kDegToRad);
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    int32_t n = 0;
    if (rng.range(0, 1) == 0) {  // A: off the nose or the tail, drifting sideways
        n = rng.range(2 * kCinematicFps, 4 * kCinematicFps);
        const float sgn = rng.range(0, 1) != 0 ? -1.0f : 1.0f;
        const float y1 = rng.rangef(3.0f, 7.0f) * sgn * e;
        s.eye.push_back(key(0, ShotKey::Segment::Spline, true, {6.0f * e * c, y1, 6.0f * e * sn}, 0.1f));
        const float y2 = rng.rangef(2.0f, 9.0f) * sgn * e;
        s.eye.push_back(key(n, ShotKey::Segment::Spline, true, {6.0f * e * c, y2, 6.0f * e * sn}, 0.1f));
    } else {  // B: a side-to-side pass
        n = 4 * kCinematicFps;
        const float y1 = -rng.rangef(6.0f, 8.0f) * e;
        s.eye.push_back(key(0, ShotKey::Segment::Spline, true, {3.0f * e * c, y1, 3.0f * e * sn}, 0.1f));
        const float y2 = rng.rangef(2.0f, 4.0f) * e;
        s.eye.push_back(key(n, ShotKey::Segment::Spline, true, {3.0f * e * c, y2, 3.0f * e * sn}, 0.1f));
    }
    s.look.push_back(key(0, ShotKey::Segment::Hold, true, {}, 0.1f));
    s.length = n;
    s.smoothing = 0.99f;
    s.look_filter = false;  // #671 +0x1bd = 0
    s.handheld = true;
    s.handheld_frames = n;
    return s;
}

bool push_in_shot(const InterestingObject& o, UnsyncedRandom& rng, BattleCamShot& out) {
    if (!o.model) return false;
    const Vec3 e = o.half_extents;
    const int32_t n = rng.range(120, 150);
    const float h = static_cast<float>(rng.range(30, 40)) / 20.0f;
    const float sgn = rng.range(0, 1) != 0 ? 1.0f : -1.0f;  // 0x4a4e30: a nonzero draw is +1 (the others: zero is +1)
    const ObjectFrame& m = o.frame;
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    s.eye.push_back(key(0, ShotKey::Segment::Spline, false, m.apply({2.0f * sgn * e.x, 2.0f * e.y, 2.0f * h * e.z}), 0.25f));
    s.eye.push_back(key(n, ShotKey::Segment::Spline, false, m.apply({sgn * e.x, 2.0f * e.y, h * e.z}), 0.0f, 0.25f));
    s.look.push_back(key(0, ShotKey::Segment::Spline, true, {0.0f, 0.0f, 0.25f * h * e.z}, 0.25f));
    s.look.push_back(key(n, ShotKey::Segment::Spline, true, {0.0f, -2.0f * e.y, 0.1f * h * e.z}, 0.0f, 0.25f));
    s.length = n;
    s.look_filter = true;  // #671 +0x1bd = 1
    s.handheld = true;
    s.handheld_frames = n;
    out = std::move(s);
    return true;
}

bool drive_by_shot(const InterestingObject& o, UnsyncedRandom& rng, BattleCamShot& out) {
    if (!o.model) return false;
    const Vec3 e = o.half_extents;
    const int32_t n = rng.range(60, 90);
    const float sgn = rng.range(0, 1) == 0 ? 1.0f : -1.0f;
    const float hi = std::clamp(5.0f * e.z, 50.0f, 125.0f);
    const int32_t variant = rng.range(0, 2);
    const ObjectFrame& m = o.frame;
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    s.length = 2 * n;
    const auto eye = [&](int32_t frame, Vec3 local, float ease_in) {
        s.eye.push_back(key(frame, ShotKey::Segment::Spline, false, m.apply(local), 0.0f, ease_in));
    };
    if (variant == 2) {  // low, 7 up: the look on world points over the vehicle
        eye(0, {2.0f * sgn * e.x, -3.0f * e.y, 7.0f}, 0.0f);
        eye(2 * n, {2.0f * sgn * e.x, -2.0f * e.y, 7.0f}, 0.25f);
        s.look.push_back(key(0, ShotKey::Segment::Spline, false, m.apply({0.0f, 0.0f, 30.0f}), 0.25f));
        s.look.push_back(key(2 * n, ShotKey::Segment::Spline, false, m.apply({0.0f, 0.0f, 20.0f}), 0.25f));
    } else if (variant == 1) {
        eye(0, {3.0f * sgn * e.x, -3.0f * e.y, hi}, 0.0f);
        eye(2 * n, {2.0f * sgn * e.x, -e.y, e.z}, 0.25f);
        s.look.push_back(key(0, ShotKey::Segment::Spline, true, {0.0f, -e.y, 0.0f}, 0.25f));
        s.look.push_back(key(2 * n, ShotKey::Segment::Spline, true, {}, 0.0f, 0.25f));
    } else {
        eye(0, {3.0f * sgn * e.x, 2.0f * e.y, hi}, 0.0f);
        eye(2 * n, {2.0f * sgn * e.x, 0.0f, e.z}, 0.25f);
        s.look.push_back(key(0, ShotKey::Segment::Spline, true, {}, 0.25f));
        s.look.push_back(key(2 * n, ShotKey::Segment::Spline, true, {0.0f, -3.0f * e.y, 0.0f}, 0.0f, 0.25f));
    }
    out = std::move(s);
    return true;
}

bool land_flying_shot(const InterestingObject& o, UnsyncedRandom& rng, BattleCamShot& out) {
    if (!o.model) return false;
    const Vec3 e = o.half_extents;  // [port] retail reads the ModelBox here; the port has one box
    const int32_t n = rng.range(60, 90);
    const float sgn = rng.range(0, 1) == 0 ? 1.0f : -1.0f;
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    s.eye.push_back(key(0, ShotKey::Segment::Hold, false, o.frame.apply({sgn * e.x, -e.y, e.z})));
    s.look.push_back(key(0, ShotKey::Segment::Hold, true, {}, 0.25f));
    s.length = n;
    s.look_filter = true;  // #671 +0x1bd = 1
    out = std::move(s);
    return true;
}

ObjectFrame hardpoint_eye_frame(const Vec3& attach, const Vec3& fire_x) {
    // 0x383af0 -> 0x20acd0: the angles in degrees (yaw + 360 when negative), then 0x20b350 x 0.017453292.
    float yaw = std::atan2(fire_x.y, fire_x.x) / kDegToRad;
    if (yaw < 0.0f) yaw += 360.0f;
    const float pitch = -std::atan2(fire_x.z, std::sqrt(fire_x.x * fire_x.x + fire_x.y * fire_x.y)) / kDegToRad;
    const float cy = std::cos(yaw * kDegToRad), sy = std::sin(yaw * kDegToRad);
    const float cp = std::cos(pitch * kDegToRad), sp = std::sin(pitch * kDegToRad);
    // M = Rz(yaw) Ry(pitch); M' = M Rz(90) (0x480f0), so M' (x, y, z) = M (-y, x, z).
    const Vec3 mx{cp * cy, cp * sy, -sp}, my{-sy, cy, 0.0f}, mz{sp * cy, sp * sy, cp};
    ObjectFrame f;
    f.valid = true;
    f.position = attach;
    f.axis[0] = my;
    f.axis[1] = mx * -1.0f;
    f.axis[2] = mz;
    return f;
}

bool hardpoint_shot(const InterestingObject& o, UnsyncedRandom& rng, BattleCamShot& out) {
    // Gates (0x4a47d0 [H]): the hardpoint and its target, the target not fogged or hidden, faded in to 0.75.
    if (o.hardpoint < 0 || o.hardpoint_target == 0 || !o.hardpoint_target_shown) return false;
    constexpr int32_t fps = kCinematicFps;
    const int32_t n = rng.range(120, 180);
    BattleCamShot s;
    s.target = o.id;
    s.second = o.hardpoint_target;
    s.hardpoint = o.hardpoint;
    s.interesting = true;
    ShotKey eye = key(0, ShotKey::Segment::Hold, true, Vec3{0.0f, 0.0f, 200.0f});
    eye.on_hardpoint = true;
    s.eye.push_back(eye);
    ShotKey look = key(0, ShotKey::Segment::Hold, true, Vec3{});
    look.on_second = true;
    s.look.push_back(look);
    s.length = static_cast<int32_t>(static_cast<float>(fps) * (static_cast<float>(n) / static_cast<float>(fps)));  // 0x4ad3a0
    s.handheld = true;
    s.handheld_frames = 2 * n;  // 0x4ab780(ctrl, 2n)
    s.smoothing = 0.9f;
    const int32_t z = rng.range(0, 2);  // +0x328, drawn after the keys
    ZoomTrigger t;
    t.mode = z;
    if (z != 0) {
        t.target = o.hardpoint_target;
        t.earliest = z == 2 ? n / 2 - 5 : n / 2;
    }
    s.zoom = t;
    out = std::move(s);
    return true;
}

ShakeEffect glory_shake_effect(const GloryShake& k) {
    ShakeEffect e;  // 0x49fd70 [H]: by the parameter names of 0x7d93a0
    e.frequency = static_cast<float>(k.duration) * (k.frequency / 1000.0f);
    e.x_amplitude = k.x_amplitude;
    e.y_amplitude = k.y_amplitude;
    e.ease_in = k.ease_in;
    e.ease_out = k.ease_out;
    return e;
}

namespace {
uint32_t read_u32(std::span<const uint8_t> b, size_t at) {
    return static_cast<uint32_t>(b[at]) | static_cast<uint32_t>(b[at + 1]) << 8 | static_cast<uint32_t>(b[at + 2]) << 16 |
           static_cast<uint32_t>(b[at + 3]) << 24;
}
float read_f32(std::span<const uint8_t> b, size_t at) {
    const uint32_t u = read_u32(b, at);
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof f);
    return f;
}
// One chunk header at `at` within [at, end): its id, its body and its end (the size's bit 31 marks a container).
struct Chunk {
    uint32_t id = 0;
    size_t body = 0, end = 0;
};
bool next_chunk(std::span<const uint8_t> b, size_t at, size_t end, Chunk& c) {
    if (at + 8 > end) return false;
    const size_t size = read_u32(b, at + 4) & 0x7FFFFFFFu;
    if (at + 8 + size > end) return false;  // 0x220730: a read must fit the chunk
    c = {read_u32(b, at), at + 8, at + 8 + size};
    return true;
}
// Calls f(id, offset, size) for each mini-chunk (u8 id, u8 size) of [at, end).
template <class F>
void each_mini(std::span<const uint8_t> b, size_t at, size_t end, F&& f) {
    while (at + 2 <= end) {
        const uint8_t id = b[at], size = b[at + 1];
        if (at + 2 + size > end) return;
        f(id, at + 2, static_cast<size_t>(size));
        at += 2u + size;
    }
}
// 0x4a86f0: a key child (id 4). Defaults as the record's: frame 0, mode 0, ease 0, period 300.
bool read_glory_key(std::span<const uint8_t> b, const Chunk& c, ShotKey& k) {
    k = ShotKey{};
    bool vectors_ok = true;
    each_mini(b, c.body, c.end, [&](uint8_t id, size_t at, size_t size) {
        const bool word = size >= 4;
        switch (id) {
            case 0x00: if (word) k.frame = static_cast<int32_t>(read_u32(b, at)); break;
            case 0x01:  // +0x00 world position: overwritten (the glory shot attaches every key)
            case 0x02:  // +0x0c tangent (the world-key Hermite)
                if (size < 12) vectors_ok = false;
                break;
            case 0x03:
                if (word) {
                    const uint32_t m = read_u32(b, at);  // 0 spline, 1 linear, 2 hold, 3 orbit
                    // [port] (tier 1, presentation) an unknown mode reads as a spline
                    k.segment = m <= 3 ? static_cast<ShotKey::Segment>(m) : ShotKey::Segment::Spline;
                }
                break;
            case 0x0a:
                if (size < 12) vectors_ok = false;
                else k.where = {read_f32(b, at), read_f32(b, at + 4), read_f32(b, at + 8)};
                break;
            case 0x0b: if (word) k.ease_out = read_f32(b, at); break;
            case 0x0c: if (word) k.ease_in = read_f32(b, at); break;
            case 0x16: if (word) k.period = static_cast<int32_t>(read_u32(b, at)); break;
            case 0x17: if (size >= 1) k.reverse = b[at] != 0; break;
            default: break;  // 0x04 object (overwritten), 0x05 / 0x07 / 0x08 unknown, 0x06 tangent scale (0.5)
        }
    });
    return vectors_ok;
}
// cases 2 / 3: a FOV / roll child (id 5). Defaults: frame 0, mode 1, the rest 0.
FovKey read_glory_fov(std::span<const uint8_t> b, const Chunk& c) {
    FovKey k;
    each_mini(b, c.body, c.end, [&](uint8_t id, size_t at, size_t size) {
        if (size < 4) return;
        switch (id) {
            case 0x00: k.frame = static_cast<int32_t>(read_u32(b, at)); break;
            case 0x03: k.hold = read_u32(b, at) == 2; break;
            case 0x09: k.degrees = read_f32(b, at); break;
            case 0x0b: k.ease_out = read_f32(b, at); break;
            case 0x0c: k.ease_in = read_f32(b, at); break;
            default: break;
        }
    });
    return k;
}
// case 6: a shake child (id 7).
GloryShake read_glory_shake(std::span<const uint8_t> b, const Chunk& c) {
    GloryShake k;
    each_mini(b, c.body, c.end, [&](uint8_t id, size_t at, size_t size) {
        if (size < 4) return;
        switch (id) {
            case 0x00: k.start = static_cast<int32_t>(read_u32(b, at)); break;
            case 0x0d: k.duration = static_cast<int32_t>(read_u32(b, at)); break;
            case 0x0e: k.frequency = read_f32(b, at); break;
            case 0x12: k.y_amplitude = read_f32(b, at); break;
            case 0x13: k.x_amplitude = read_f32(b, at); break;
            case 0x0b: k.ease_out = read_f32(b, at); break;
            case 0x0c: k.ease_in = read_f32(b, at); break;
            default: break;
        }
    });
    return k;
}
}  // namespace

bool parse_glory_cinematic(std::span<const uint8_t> file, GloryCinematic& out) {
    out = {};
    bool seen = false;
    size_t at = 0;
    Chunk top;
    while (next_chunk(file, at, file.size(), top)) {
        at = top.end;
        const uint32_t child = top.id <= 1 || top.id == 8 ? 4u : top.id <= 3 ? 5u : top.id == 6 ? 7u : 0u;
        if (child == 0) continue;  // unknown: skipped, not a success
        seen = true;
        size_t c_at = top.body;
        Chunk ch;
        while (next_chunk(file, c_at, top.end, ch)) {
            c_at = ch.end;
            if (ch.id != child) break;  // a child of the wrong id ends the list
            if (child == 4) {
                ShotKey k;
                if (!read_glory_key(file, ch, k)) continue;
                if (top.id == 0) out.eye.push_back(k);
                else if (top.id == 1) out.look.push_back(k);  // chunk 8: read and dropped [L: fog or depth settings]
            } else if (child == 5) {
                (top.id == 2 ? out.fov : out.roll).push_back(read_glory_fov(file, ch));
            } else {
                out.shake.push_back(read_glory_shake(file, ch));
            }
        }
    }
    return seen;
}

std::vector<std::string> glory_file_names(std::span<const std::string_view> entries) {
    std::vector<std::string> out;
    for (const std::string_view entry : entries) {
        size_t at = 0;
        while (at <= entry.size()) {
            const size_t comma = std::min(entry.find(',', at), entry.size());
            if (const std::string_view name = ascii_trim(entry.substr(at, comma - at)); !name.empty()) out.emplace_back(name);
            at = comma + 1;
        }
    }
    return out;
}

bool glory_pick(std::span<const std::string> files, UnsyncedRandom& rng, const GloryLoader& load, GloryCinematic& out) {
    if (files.empty()) return false;
    const auto i = static_cast<size_t>(rng.range(0, static_cast<int32_t>(files.size()) - 1));  // before the open
    return load && load(files[i], out);
}

std::string glory_file_path(std::string_view name) { return "Data\\Art\\Cinematics\\" + std::string(name); }

BattleCamShot glory_shot(const InterestingObject& o, const GloryCinematic& c) {
    BattleCamShot s;
    s.target = o.id;
    s.interesting = true;
    ObjectFrame r0;  // R0: the object's rotation at the start (identity without a model)
    if (o.model)
        for (int j = 0; j < 3; ++j) r0.axis[j] = o.frame.axis[j];
    int32_t last = 0;
    const auto attach = [&](std::vector<ShotKey> keys) {
        for (ShotKey& k : keys) {
            k.attached = true;        // +0x2c = the object
            k.translate_only = true;  // +0x51 = 1
            k.where = r0.apply(k.where);
            last = std::max(last, k.frame);
        }
        return keys;
    };
    s.eye = attach(c.eye);
    s.look = attach(c.look);
    s.fov_keys = c.fov;
    s.roll_keys = c.roll;
    s.shakes = c.shake;
    constexpr int32_t fps = kCinematicFps;
    s.length = static_cast<int32_t>(static_cast<float>(fps) * (static_cast<float>(last) / static_cast<float>(fps)));  // 0x4ad3a0
    s.smoothing = 0.0f;
    s.look_filter = false;
    s.handheld = false;
    s.terrain_clamp = false;
    return s;
}

bool interesting_shot(const InterestingObject& o, bool space, const InterestingCategories& c, UnsyncedRandom& rng,
                      BattleCamShot& out, const GloryLoader& load_glory) {
    // Steps 1 - 3 (docs/re/BATTLE_CAM.md "The dispatcher"). Step 1, the glory files (#572, 0x4a3b40): the pick is drawn
    // before the file is opened, so a file that fails still costs the draw. Step 2 (the terrain clamp) is
    // BattleCam::start's; step 3 is the hardpoint shot (#571).
    if (GloryCinematic g; glory_pick(o.glory_files, rng, load_glory, g)) {
        out = glory_shot(o, g);
        return true;
    }
    if (o.hardpoint >= 0 && hardpoint_shot(o, rng, out)) return true;
    if ((o.category & c.fighter) != 0) {  // step 4
        out = fighter_chase_shot(o, rng);
        return true;
    }
    if ((o.category & c.infantry) != 0 && push_in_shot(o, rng, out)) return true;  // step 5
    if (rng.range(0, 3) == 0) {  // step 6: the static shot for a quarter of what gets here
        out = static_shot(o, space, rng);
        return true;
    }
    if ((o.category & (c.corvette | c.bomber)) != 0) {  // step 7: the attack run or the chase, on a coin
        if (rng.range(0, 1) == 0) {
            if (attack_run_shot(o, rng, out)) return true;
        } else {
            out = fighter_chase_shot(o, rng);
            return true;
        }
    }
    if ((o.category & c.frigate) != 0 && attack_run_shot(o, rng, out)) return true;  // step 8
    if ((o.category & c.vehicle) != 0 && drive_by_shot(o, rng, out)) return true;  // step 9
    if (!o.locomotor) {  // step 10: the structure shot (it never fails)
        out = structure_shot(o, rng);
        return true;
    }
    // Step 11: a flyer (in space too), then on land by size.
    if (o.flying && land_flying_shot(o, rng, out)) return true;
    if (!space && (length(o.half_extents) < 30.0f ? push_in_shot(o, rng, out) : drive_by_shot(o, rng, out))) return true;
    if (rng.range(0, 1) == 0) {  // step 12: the orbit or the fly-past
        out = orbit_shot(o, rng);
        return true;
    }
    return fly_past_shot(o, space, rng, out);
}

CinematicPose sample_battle_shot(const BattleCamShot& shot, const KeyAnchors& anchors, int32_t clock, float alpha) {
    // #1608: both ends use the same already interpolated ship frame. Only the local
    // keyed motion advances between them. Never interpolate across a shot change.
    const Vec3 eye = shot_keys_eye(shot.eye, shot.look, clock, anchors);
    const Vec3 look = shot_keys_look(shot.look, clock, anchors);
    if (clock <= 0 || alpha >= 1.0f) return {eye, look};
    const Vec3 prev_eye = shot_keys_eye(shot.eye, shot.look, clock - 1, anchors);
    const Vec3 prev_look = shot_keys_look(shot.look, clock - 1, anchors);
    return {prev_eye * (1.0f - alpha) + eye * alpha, prev_look * (1.0f - alpha) + look * alpha};
}

// [port] #1628, tier 1 (menu playback and test_flyby_turn): smooth abrupt
// clearance and heading changes only on menu flybys. Leave authored travel intact.
CinematicPose FlybyPath::sample(int32_t clock, float alpha, Vec3 eye, Vec3 look, Vec3 clearance) {
    if (clock != clock_) {
        const bool first = clock_ < 0 || clock < clock_;
        if (!first) {
            // Losing a hull can release the entire clearance offset at once.
            // Limit the correction to 900 units/s without slowing a wide orbit.
            constexpr float max_step = 900.0f / kCinematicFps;
            const Vec3 delta = clearance - current_.clearance;
            const float step = length(delta);
            if (step > max_step) clearance = current_.clearance + delta * (max_step / step);
        }
        const Vec3 aim = look - (eye + clearance);
        const float distance = length(aim);
        Vec3 forward = first ? Vec3{0, 1, 0} : current_.forward;
        if (distance > 0.001f) forward = aim * (1.0f / distance);
        if (!first) {
            // A target entering from hyperspace can cross the camera in one tick.
            // Turn on the unit sphere, independent of the target's range.
            constexpr float max_turn = 90.0f * kDegToRad / kCinematicFps;
            const Vec3 from = current_.forward;
            const float cosine = tactical::dot(from, forward);
            if (cosine < std::cos(max_turn)) {
                Vec3 tangent = forward - from * cosine;
                if (length(tangent) < 0.001f)
                    tangent = tactical::cross(from, std::abs(from.z) < 0.9f ? Vec3{0, 0, 1} : Vec3{1, 0, 0});
                forward = from * std::cos(max_turn) + tangent * (std::sin(max_turn) / length(tangent));
            }
        }
        previous_ = middle_;
        middle_ = current_;
        current_ = {eye, clearance, forward, std::max(1.0f, distance)};
        if (first) previous_ = middle_ = current_;
        clock_ = clock;
    }
    // Quadratic B-spline. Adjacent intervals share the midpoint and tangent
    // at each join. Only the sample fraction changes on repeated draws.
    const float a = 0.5f * (1.0f - alpha) * (1.0f - alpha);
    const float c = 0.5f * alpha * alpha;
    const float b = 1.0f - a - c;
    const Vec3 travel = middle_.eye + (current_.eye - middle_.eye) * alpha;
    const Vec3 position = travel + previous_.clearance * a + middle_.clearance * b + current_.clearance * c;
    const Vec3 direction = previous_.forward * a + middle_.forward * b + current_.forward * c;
    const float range = previous_.distance * a + middle_.distance * b + current_.distance * c;
    return {position, position + direction * (range / length(direction))};
}

float battle_cam_far_clip(bool space, float tactical_far) {
    // #1606: a long space flyby can frame a fleet beyond the stock cinematic range.
    return space ? std::max(10000.0f, tactical_far) : 10000.0f;
}

tactical::Vec3 clear_space_battle_cam_eye(tactical::Vec3 eye, std::span<const HullClearanceObject> objects, float margin,
                                         std::optional<float> previous_z) {
    const float pad = margin > 0.0f ? margin : 0.0f;
    const auto radius = [pad](const HullClearanceObject& obj) {
        if (!obj.drawable || obj.background || obj.hidden_or_inactive || !obj.combat_unit) return 0.0f;
        const float max_he = std::max({obj.half_extents.x, obj.half_extents.y, obj.half_extents.z});
        return max_he > 0.0f && std::isfinite(max_he) ? max_he + pad : 0.0f;
    };
    // A push away from one ship can enter the previous ship. Recheck after each pass,
    // allowing a small clearance for rounding at large world coordinates.
    constexpr float slack = 0.005f;
    for (int pass = 0; pass < 4; ++pass) {
        bool moved = false;
        for (const auto& obj : objects) {
            const float r = radius(obj);
            if (r == 0.0f) continue;
            const Vec3 delta = eye - obj.position;
            const float d2 = tactical::dot(delta, delta);
            if (!(d2 < r * r)) continue;
            const float d = std::sqrt(d2);
            const Vec3 n = d > 1e-3f ? delta * (1.0f / d) : Vec3{0.0f, 0.0f, 1.0f};
            eye = obj.position + n * (r + slack);
            moved = true;
        }
        if (!moved) return eye;
    }
    // Opposing normals can cycle forever. Pick the previous eye's side of the
    // first obstructing hull and keep moving that way through the overlap.
    float side = 0.0f;
    float pass_z;
    do {
        pass_z = eye.z;
        for (const auto& obj : objects) {
            const float r = radius(obj);
            const Vec3 delta = eye - obj.position;
            const float h2 = r * r - delta.x * delta.x - delta.y * delta.y;
            if (h2 <= delta.z * delta.z) continue;
            if (side == 0.0f) side = previous_z.value_or(eye.z) < obj.position.z ? -1.0f : 1.0f;
            eye.z = obj.position.z + side * (std::sqrt(h2) + slack);
        }
    } while (side * (eye.z - pass_z) > 0.0f);
    return eye;
}

}  // namespace alamo::game
