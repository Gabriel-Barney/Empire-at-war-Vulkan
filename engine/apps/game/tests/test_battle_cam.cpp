// alamo_game_battle_cam_tests (data-free): the tactical battle-cam controller (#462, docs/re/BATTLE_CAM.md;
// battle_cam.hpp). Covered:
// - the key evaluator's orbit after the last key (0x49c810): the angle at the hold end, a quarter turn, a full turn, both
//   directions, and the look held on the object;
// - the hero clash shot (0x4a4ac0): the radius clamps and the keys;
// - Cinematic View (0x4a6790): yaw and pitch per view, the distance clamp, the offset;
// - the state machine (0x2cbd00 / 0x2cc080 / 0x2cca80 / 0x2cc3e0 / 0x2cbc40): Movie Mode on key up and its gates, the
//   next clash, Esc, Cinematic View's steps and key rules, the mouse rules, the smoothing;
// - #671 the look filter (0x4a96d0 / 0x49ff50) against a written-out reference, and the +0x1bd flag per template;
// - #571 the hardpoint shot: the pick's hardpoint draw (0x2cd0d0), the eye frame on the bones (0x49d640), the template
//   and its gates (0x4a47d0), the dispatcher step, and the FOV zoom trigger and keys (0x49bdf0);
// - #572 the Glory_Cinematics files: the .tec parser (0x4a7ce0) on a fixture file, the glory shot (0x4a3b40), the
//   dispatcher's step 1 with its draw and fall-through, the FOV / roll keys and the death path (0x2cc940).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <optional>
#include <string_view>
#include <vector>

#include "alamo/game/battle_cam.hpp"
#include "alamo/game/camera_playback.hpp"
#include "alamo/game/battle_fx.hpp"
#include "alamo/game/game_controls.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "shared_game_data.hpp"


using namespace alamo::game;
using ::alamo::test::g_fail;
using V3 = ::alamo::tactical::Vec3;
using State = BattleCam::State;
using Key = BattleCam::Key;

namespace {

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }
bool near(const V3& a, const V3& b, float eps = 1e-2f) { return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps); }

ObjectFrame frame_at(V3 p) {
    ObjectFrame f;
    f.valid = true;
    f.position = p;
    return f;
}

void test_orbit() {
    // The hero clash keys on a hero at (100, 50, 0), E = (20, 20, 20): R = 150 (7.5 x 20, inside 125..500).
    const BattleCamShot s = hero_clash_shot(7, 1, {20.0f, 20.0f, 20.0f}, false, false);
    CHECK(near(hero_clash_radius({20.0f, 20.0f, 20.0f}, false), 150.0f));
    CHECK(near(hero_clash_radius({1.0f, 1.0f, 1.0f}, false), 125.0f));      // under the floor: the floor
    CHECK(near(hero_clash_radius({100.0f, 100.0f, 100.0f}, false), 500.0f));  // over the cap: the cap
    CHECK(near(hero_clash_radius({1.0f, 1.0f, 1.0f}, true), 250.0f));        // mode type 2: 250..1000
    CHECK(near(hero_clash_radius({200.0f, 200.0f, 200.0f}, true), 1000.0f));
    CHECK(s.eye.size() == 2 && s.look.size() == 1 && s.target == 7 && s.clash == 1);
    CHECK(s.eye.size() == 2 && s.eye[1].frame == 45 && s.eye[1].segment == ShotKey::Segment::Orbit && s.eye[1].period == 600);
    const ObjectFrame f = frame_at({100.0f, 50.0f, 0.0f});
    const float z = 6.0f;
    const V3 look = shot_keys_look(s.look, 100, f, z);
    CHECK(near(look, {100.0f, 50.0f, 6.0f}));
    // Frames 0..45: held at (0, R, 0.67R) in the hero's frame (+ the z adjust).
    const V3 held{100.0f, 200.0f, 100.5f + 6.0f};
    CHECK(near(shot_keys_eye(s.eye, s.look, 0, f, z), held));
    CHECK(near(shot_keys_eye(s.eye, s.look, 45, f, z), held));
    // A quarter turn (150 frames after 45) counter-clockwise about +Z: (0, R) -> (-R, 0).
    CHECK(near(shot_keys_eye(s.eye, s.look, 195, f, z), {-50.0f, 50.0f, 106.5f}));
    // #1608: an orbit advances on subframes, using the already interpolated anchor exactly once.
    const KeyAnchors anchors{f, z, f, z, f};
    const V3 before = shot_keys_eye(s.eye, s.look, 194, f, z);
    const V3 after = shot_keys_eye(s.eye, s.look, 195, f, z);
    CHECK(near(sample_battle_shot(s, anchors, 195, 0.0f).eye, before));
    CHECK(near(sample_battle_shot(s, anchors, 195, 0.5f).eye, (before + after) * 0.5f));
    CHECK(near(sample_battle_shot(s, anchors, 195, 1.0f).eye, after));
    CHECK(near(sample_battle_shot(s, anchors, 0, 0.25f).eye, held));
    // A full turn (600 frames) is back at the start.
    CHECK(near(shot_keys_eye(s.eye, s.look, 645, f, z), held));
    // reverse: a quarter turn clockwise, (0, R) -> (R, 0).
    const BattleCamShot r = hero_clash_shot(7, 1, {20.0f, 20.0f, 20.0f}, false, true);
    CHECK(near(shot_keys_eye(r.eye, r.look, 195, f, z), {250.0f, 50.0f, 106.5f}));
    // The circle follows the hero's facing: rotated 90 degrees, the held eye is on its new +Y side.
    ObjectFrame turned = f;
    turned.axis[0] = {0.0f, 1.0f, 0.0f};
    turned.axis[1] = {-1.0f, 0.0f, 0.0f};
    CHECK(near(shot_keys_eye(s.eye, s.look, 10, turned, z), {-50.0f, 50.0f, 106.5f}));
    // A non-orbit last key is held, and a look Orbit segment yields (0, 0, 0) (0x49de50 has no mode-3 branch).
    std::vector<ShotKey> lk(2);
    lk[0].segment = ShotKey::Segment::Orbit;
    lk[0].attached = true;
    lk[1].frame = 100;
    CHECK(near(shot_keys_look(lk, 50, f, z), {0.0f, 0.0f, 0.0f}));
}

void test_views() {
    CHECK(near(cinematic_view_yaw(0), 0.0f) && near(cinematic_view_yaw(1), 315.0f) && near(cinematic_view_yaw(2), 270.0f));
    CHECK(near(cinematic_view_yaw(7), 45.0f) && near(cinematic_view_yaw(8), 0.0f));
    CHECK(near(cinematic_view_pitch(true), 30.0f) && near(cinematic_view_pitch(false), 45.0f));
    // d = clamp(3 x avg(E), 3|E|, 10|E|): a cube gives 3 x 10 = 30 under 3|E| = 51.96: the floor.
    const V3 cube{10.0f, 10.0f, 10.0f};
    CHECK(near(cinematic_view_distance(cube), 3.0f * std::sqrt(300.0f)));
    CHECK(near(cinematic_view_distance(cube, 3.0f), 90.0f));           // inside the band
    CHECK(near(cinematic_view_distance(cube, 100.0f), 10.0f * std::sqrt(300.0f)));  // the cap
    // The offset: view 0 on the object's +Y side, up by the pitch; yaw 90 on its -X side.
    CHECK(near(cinematic_view_offset(0.0f, 30.0f, 100.0f), {0.0f, 86.6025f, 50.0f}));
    CHECK(near(cinematic_view_offset(90.0f, 0.0f, 100.0f), {-100.0f, 0.0f, 0.0f}));
    const BattleCamShot s = cinematic_view_shot(9, cube, 0.0f, 45.0f, 3.0f);
    CHECK(s.target == 9 && s.clash == 0 && s.eye.size() == 1 && s.look.size() == 1 && s.smoothing && near(*s.smoothing, 0.9f));
    CHECK(!s.eye.empty() && s.eye[0].attached && s.eye[0].segment == ShotKey::Segment::Linear);
    // One linear key each: held, and attached, so it follows the object.
    const ObjectFrame f = frame_at({0.0f, 0.0f, 0.0f});
    CHECK(near(shot_keys_eye(s.eye, s.look, 500, f, 0.0f), {0.0f, 63.6396f, 63.6396f}));
}

// A world of picks the tests drive: a selection that can be viewed, a clash list of ids 1..n.
struct World {
    bool selection = true;
    std::vector<uint64_t> clashes;
    int view_calls = 0;
    // #568: the interesting-object shots handed out in turn (empty: none), and the calls' `first`.
    std::vector<BattleCamShot> interesting;
    std::vector<bool> interesting_first;
    uint32_t last_view_target = 0xFFFFFFFFu;
    std::optional<BombingRunView> run;  // #563: the local bombing run in progress, if any
    UnsyncedRandom run_rng{7};
    BattleCamPicks picks() {
        BattleCamPicks p;
        p.bombing_run = [this](BattleCamShot& out) { return run && bombing_run_shot(*run, run_rng, out); };
        p.view = [this](uint32_t target, uint32_t& id, V3& half_extents) {
            ++view_calls;
            last_view_target = target;
            if (target == 0 && !selection) return false;
            id = target != 0 ? target : 9;
            half_extents = {10.0f, 10.0f, 10.0f};
            return true;
        };
        p.interesting = [this](bool first, BattleCamShot& out) {
            interesting_first.push_back(first);
            if (interesting.empty()) return false;
            out = interesting.front();
            interesting.erase(interesting.begin());
            return true;
        };
        p.clash = [this](uint64_t after, BattleCamShot& out) {
            if (clashes.empty()) return false;
            size_t pick = 0;
            for (size_t i = 0; i < clashes.size(); ++i)
                if (clashes[i] == after) {
                    if (clashes.size() == 1) return false;
                    pick = (i + 1) % clashes.size();
                }
            out = hero_clash_shot(static_cast<uint32_t>(100 + clashes[pick]), clashes[pick], {20.0f, 20.0f, 20.0f}, false, false);
            return true;
        };
        return p;
    }
};

void test_movie_mode() {
    World w;
    BattleCamGates g;
    BattleCam cam;
    // No clash (and no bombing run, no interesting object here): Movie Mode frames nothing.
    CHECK(!cam.movie_key_up(g, w.picks()) && !cam.active());
    w.clashes = {1, 2};
    // The gates: ENABLE_COMBAT_CINEMATIC off or LOCK_CONTROLS on, nothing; In_Game_Cinematics off, no shot.
    BattleCamGates off = g;
    off.combat_cinematic = false;
    CHECK(!cam.movie_key_up(off, w.picks()) && !cam.active());
    off = g;
    off.controls_locked = true;
    CHECK(!cam.movie_key_up(off, w.picks()) && !cam.active());
    off = g;
    off.in_game_cinematics = false;
    CHECK(!cam.movie_key_up(off, w.picks()) && !cam.active());
    // Key up: the first clash.
    CHECK(cam.movie_key_up(g, w.picks()) && cam.state() == State::Movie && cam.shot().clash == 1 && cam.shot().target == 101);
    const uint32_t s1 = cam.serial();
    // Held key down in state 3: swallowed, the hold set; key up: the next clash (wrapping), never the same one.
    CHECK(cam.key_down(Key::MovieMode, g, w.picks()) && cam.key_held());
    CHECK(cam.movie_key_up(g, w.picks()) && !cam.key_held() && cam.shot().clash == 2 && cam.serial() == s1 + 1);
    CHECK(cam.movie_key_up(g, w.picks()) && cam.shot().clash == 1);
    w.clashes = {1};
    CHECK(!cam.movie_key_up(g, w.picks()) && cam.state() == State::Movie && cam.shot().clash == 1);  // the shot runs on
    // Other keys pass; Esc stops.
    CHECK(!cam.key_down(Key::Other, g, w.picks()) && cam.active());
    CHECK(!cam.key_down(Key::Tether, g, w.picks()) && cam.active());
    CHECK(cam.key_down(Key::Escape, g, w.picks()) && !cam.active());
    // The clash ends: the next one, else stop.
    w.clashes = {1, 2};
    CHECK(cam.movie_key_up(g, w.picks()) && cam.shot().clash == 1);
    w.clashes = {2};
    cam.clash_ended(w.picks());
    CHECK(cam.state() == State::Movie && cam.shot().clash == 2);
    w.clashes.clear();
    cam.clash_ended(w.picks());
    CHECK(!cam.active());
    // Esc with nothing running passes through (the pause menu keeps it).
    CHECK(!cam.key_down(Key::Escape, g, w.picks()));
}

void test_mouse() {
    World w;
    w.clashes = {1};
    BattleCamGates g;
    BattleCam cam;
    CHECK(cam.movie_key_up(g, w.picks()));
    // 1920 x 1080: under 96 x 54 pixels per move is swallowed, the baseline follows every move, so slow drags never stop it.
    cam.mouse(500, 500, 1920, 1080, false, 0.0f, w.picks());
    cam.mouse(590, 540, 1920, 1080, false, 0.0f, w.picks());
    cam.mouse(680, 590, 1920, 1080, false, 0.0f, w.picks());
    CHECK(cam.active());
    cam.mouse(780, 590, 1920, 1080, false, 0.0f, w.picks());  // 100 px
    CHECK(!cam.active());
    CHECK(cam.movie_key_up(g, w.picks()));
    cam.mouse(780, 590, 1920, 1080, true, 0.0f, w.picks());  // a button
    CHECK(!cam.active());
    CHECK(cam.movie_key_up(g, w.picks()));
    cam.mouse(780, 590, 1920, 1080, false, 1.0f, w.picks());  // the wheel
    CHECK(!cam.active());
    // Cinematic View: the dominant axis / 4 turns the view; pitch clamped to +-80, yaw wrapped; buttons do not end it.
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && cam.state() == State::View);
    cam.mouse(100, 100, 1920, 1080, false, 0.0f, w.picks());
    cam.mouse(140, 110, 1920, 1080, false, 0.0f, w.picks());  // dx 40 dominant: yaw -= 10
    CHECK(near(cam.view_yaw(), 350.0f) && near(cam.view_pitch(), 45.0f));
    cam.mouse(140, 400, 1920, 1080, true, 0.0f, w.picks());  // dy 290: pitch += 72.5, clamped
    CHECK(cam.state() == State::View && near(cam.view_pitch(), 80.0f) && near(cam.view_yaw(), 350.0f));
    CHECK(w.last_view_target == 9 && cam.shot().target == 9);  // the turn rebuilds the framed object's view
    CHECK(!cam.shot().eye.empty() && cam.shot().eye[0].where.z > 0.0f);  // the eye key rebuilt high above
}

// #1611: in the TR Eiattu entry the horizon rises and the ship shrinks as control approaches.
// The renderer reads the orbit, while the listener reads the eye.
void test_space_entry() {
    alamo::ui::CameraParams start;
    start.target = {50, 70, 20};
    start.orbit_yaw = -1.1f;
    start.orbit_pitch = 0.65f;
    start.distance = 3000.0f;
    const auto eye = [](const alamo::ui::CameraParams& p) {
        const float xy = p.distance * std::cos(p.orbit_pitch);
        return V3{p.target.x + xy * std::cos(p.orbit_yaw), p.target.y + xy * std::sin(p.orbit_yaw),
                  p.target.z + p.distance * std::sin(p.orbit_pitch)};
    };
    start.eye = eye(start);
    CinematicView view;
    auto space = alamo::ui::space_mode_defaults();
    space.distance_max = 2900;
    alamo::ui::TacticalCameraController camera(space);
    camera.set_distance(1000);
    view.begin_entry(camera, alamo::objects::kNoObjectId);
    CHECK(near(camera.distance(), 1000));
    view.begin_entry(camera, 42);
    CHECK(view.entry_left == 5.0 && view.entry_ship == 42);
    CHECK(near(camera.distance(), 2900) && near(camera.target_distance(), 2900));
    auto arrival = camera.params(16.0f / 9.0f);
    const V3 origin = arrival.target;
    view.entry_left = 4.0;
    CHECK(view.apply_entry(arrival, &origin));
    CHECK(arrival.distance < camera.distance() / 3 && arrival.target.z > origin.z);
    CHECK(arrival.orbit_pitch < camera.params(16.0f / 9.0f).orbit_pitch / 4);
    auto rising = camera.params(16.0f / 9.0f);
    view.entry_left = 2.5;
    CHECK(view.apply_entry(rising, &origin));
    CHECK(rising.distance > arrival.distance && rising.orbit_pitch > arrival.orbit_pitch);
    CHECK(near(rising.eye, eye(rising)));
    // The retail fly-in holds its second framing from 3.7 s until the HUD returns at 5 s.
    auto hold = camera.params(16.0f / 9.0f);
    view.entry_left = 1.25;
    CHECK(view.apply_entry(hold, &origin));
    auto late = camera.params(16.0f / 9.0f);
    view.entry_left = 0.25;
    CHECK(view.apply_entry(late, &origin));
    CHECK(near(hold.distance, late.distance) && near(hold.eye, late.eye));
    // The hull stays larger than at handoff while the planet fills the background.
    const auto normal = camera.params(16.0f / 9.0f);
    CHECK(hold.fov_x < normal.fov_x && near(hold.fov_x, late.fov_x));
    const float scale = hold.distance * std::tan(hold.fov_x * 0.5f) / (normal.distance * std::tan(normal.fov_x * 0.5f));
    CHECK(scale > 0.70f && scale < 0.77f);
    CHECK(near(hold.target.z, origin.z));
    const V3 arriving{1050, 70, 20};
    auto tracked = start;
    view.entry_left = CinematicView::kArrivalSeconds;
    CHECK(view.apply_entry(tracked, &arriving));
    CHECK(tracked.target.z < arrival.target.z);
    CHECK(tracked.target.x > start.target.x && tracked.target.x < arriving.x);
    auto flyby = start;
    view.entry_left = 3.5;
    CHECK(view.apply_entry(flyby, &arriving) && near(flyby.target.x, 970));
    CHECK(tracked.distance > flyby.distance);
    view.entry_left = CinematicView::kArrivalSeconds / 2;
    auto mid = start;
    CHECK(view.apply_entry(mid, &arriving));
    CHECK(mid.target.x > start.target.x && mid.target.x < arriving.x && near(mid.eye, eye(mid)));
    auto lost = start;
    CHECK(view.apply_entry(lost) && near(lost.target, mid.target) && near(lost.eye, mid.eye));
    view.entry_left = 1.1;
    auto settled = start;
    CHECK(view.apply_entry(settled, &arriving) && near(settled.target, start.target));
    view.begin_entry(camera, alamo::objects::kNoObjectId);
    CHECK(!view.entry_position && view.entry_left == 5.5);
    auto first = start;
    CHECK(view.apply_entry(first));
    CHECK(near(first.distance, 1500) && near(first.orbit_pitch, 0.13f));
    CHECK(near(first.eye, eye(first)));
    view.entry_left = CinematicView::kEntrySeconds / 2;
    mid = start;
    CHECK(view.apply_entry(mid));
    CHECK(near(mid.distance, 2250) && near(mid.orbit_pitch, 0.39f));
    for (bool tracking : {false, true}) {
        for (int hz : {30, 60, 144}) {
            view.begin_entry(camera, tracking ? 42 : alamo::objects::kNoObjectId);
            auto prev = start;
            const int frames = static_cast<int>(hz * view.entry_duration());
            for (int i = 0; i <= frames; ++i) {
                view.entry_left = view.entry_duration() - static_cast<double>(i) / hz;
                auto p = start;
                CHECK(view.apply_entry(p, tracking ? &arriving : nullptr) == (i < frames));
                if (i > 0 && i < frames) {
                    if (tracking && view.entry_left > 3.8) CHECK(p.distance <= prev.distance);
                    else CHECK(p.distance >= prev.distance);
                    CHECK(p.orbit_pitch >= prev.orbit_pitch);
                }
                CHECK(near(p.eye, eye(p)) && near(p.orbit_yaw, start.orbit_yaw));
                if (!tracking) CHECK(near(p.target, start.target));
                if (i == frames) {
                    CHECK(near(prev.distance, start.distance, 1.0f));
                    if (tracking) CHECK(prev.fov_x < start.fov_x);
                    CHECK(near(prev.target, start.target, 1.0f));
                }
                prev = p;
            }
            CHECK(near(prev.eye, start.eye) && near(prev.distance, start.distance));
        }
    }
}

void test_cinematic_view() {
    World w;
    BattleCamGates g;
    g.space = true;
    BattleCam cam;
    // In_Game_Cinematics off: the key is swallowed and nothing opens.
    BattleCamGates off = g;
    off.in_game_cinematics = false;
    CHECK(cam.key_down(Key::CinematicView, off, w.picks()) && !cam.active());
    // Nothing selected: swallowed, nothing opens.
    w.selection = false;
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && !cam.active());
    w.selection = true;
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && cam.state() == State::View && cam.view() == 0);
    CHECK(near(cam.view_yaw(), 0.0f) && near(cam.view_pitch(), 30.0f));
    // View 0: other keys pass; the Movie Mode key passes too.
    CHECK(!cam.key_down(Key::Other, g, w.picks()) && cam.active());
    CHECK(!cam.key_down(Key::MovieMode, g, w.picks()) && cam.active());
    // Steps through the 8 views, wrapping after the last.
    for (int i = 1; i <= 7; ++i) CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && cam.view() == i);
    CHECK(near(cam.view_yaw(), 45.0f));
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && cam.view() == 0);
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && cam.view() == 1);
    // A view above 0: Ctrl is swallowed and keeps it; any other key stops and is swallowed.
    CHECK(cam.key_down(Key::Control, g, w.picks()) && cam.active());
    CHECK(cam.key_down(Key::Other, g, w.picks()) && !cam.active());
    // In a view, the Movie Mode key up stops the cam.
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && cam.state() == State::View);
    CHECK(cam.movie_key_up(g, w.picks()) && !cam.active());
    // Esc stops view 0.
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && cam.key_down(Key::Escape, g, w.picks()) && !cam.active());
    // [port] the selection emptied: the next view step stops the cam.
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()));
    w.selection = false;
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && !cam.active());
}

// #564: the wheel zoom (0x4ac520), the sticky terrain clamp (+0x315), the handheld noise (0x4ab780).
void test_polish() {
    World w;
    BattleCamGates g;
    BattleCam cam;
    CHECK(near(cam.zoom(), 1.0f) && !cam.terrain_clamp());
    // E = (10, 10, 10): 3 avg(E) = 30, |E| = 17.32, so d in [51.96, 173.2].
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()) && cam.terrain_clamp());
    const float lo = 3.0f * std::sqrt(300.0f), hi = 10.0f * std::sqrt(300.0f);
    // The first notch from a fresh view is computed from 30 (unclamped) and clamped back to 3|E|: the factor jumps there.
    cam.mouse(100, 100, 1920, 1080, false, 1.0f, w.picks());
    CHECK(cam.state() == State::View && near(cam.zoom(), lo / 30.0f));
    // Wheel towards the user (-): 25 units further per notch.
    cam.mouse(100, 100, 1920, 1080, false, -2.0f, w.picks());
    CHECK(near(cam.zoom(), (lo + 50.0f) / 30.0f));
    const V3 eye = cam.shot().eye.empty() ? V3{} : cam.shot().eye[0].where;
    CHECK(near(std::sqrt(::alamo::tactical::dot(eye, eye)), lo + 50.0f, 0.01f));  // the eye key rebuilt at the new distance
    cam.mouse(100, 100, 1920, 1080, false, -100.0f, w.picks());
    CHECK(near(cam.zoom(), hi / 30.0f));  // clamped to 10|E|
    // The factor survives the stop and the next view; the clamp flag survives too.
    const float z = cam.zoom();
    cam.stop();
    CHECK(near(cam.zoom(), z) && cam.terrain_clamp());
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()));
    CHECK(!cam.shot().eye.empty() && near(std::sqrt(::alamo::tactical::dot(cam.shot().eye[0].where, cam.shot().eye[0].where)), hi, 0.01f));
    // The terrain clamp: 15 over the highest of the 9 samples at +-15; an eye already higher is kept.
    const auto ground = [](float x, float y) { return x > 110.0f ? 80.0f : (y < -5.0f ? 40.0f : 0.0f); };
    CHECK(near(terrain_clamped_eye({100.0f, 0.0f, 10.0f}, ground), {100.0f, 0.0f, 95.0f}));   // the x + 15 column: 80 + 15
    CHECK(near(terrain_clamped_eye({0.0f, 0.0f, 10.0f}, ground), {0.0f, 0.0f, 55.0f}));       // the y - 15 row: 40 + 15
    CHECK(near(terrain_clamped_eye({0.0f, 100.0f, 10.0f}, ground), {0.0f, 100.0f, 15.0f}));   // flat: 0 + 15
    CHECK(near(terrain_clamped_eye({0.0f, 100.0f, 30.0f}, ground), {0.0f, 100.0f, 30.0f}));
    CHECK(near(terrain_clamped_eye({0.0f, 0.0f, 10.0f}, {}), {0.0f, 0.0f, 10.0f}));             // no terrain
    // The handheld noise: both shots carry it; its parameters.
    CHECK(cam.shot().handheld);
    CHECK(hero_clash_shot(1, 1, {20.0f, 20.0f, 20.0f}, false, false).handheld);
    const ShakeEffect e = handheld_shake(kHandheldFrames);
    CHECK(near(e.x_amplitude, 20.0f) && near(e.y_amplitude, 20.0f) && near(e.roll_amplitude, 0.0f) && near(e.noise_offset, 0.0f));
    CHECK(near(e.ease_in, 0.0f) && near(e.ease_out, 0.1f));
    CHECK(near(e.frequency, 0.01f * static_cast<float>(kHandheldFrames), 1.0f));
    CHECK(near(handheld_shake(600).frequency, 6.0f));
    // Over a shot: s = 0.01 x the frames since the start, so 100 frames = one noise cell; it moves, without roll.
    CameraShake shake;
    CHECK(shake.start(handheld_shake(kHandheldFrames), 0, kHandheldFrames));
    const CameraShake::Sample a = shake.evaluate(150, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
    CHECK(near(a.roll_deg, 0.0f) && (a.offset.x != 0.0f || a.offset.z != 0.0f));
    CHECK(std::fabs(a.offset.x) <= 40.0f && std::fabs(a.offset.z) <= 40.0f && near(a.offset.y, 0.0f));
    const auto pose = [&](int clock, float alpha) {
        return apply_shake({}, {0, 1, 0}, 0.0f, shake, clock, alpha);
    };
    const auto first = pose(149, 1), last = pose(150, 1), mid = pose(150, 0.5f);
    CHECK(near(first.look, pose(150, 0).look));
    CHECK(near(mid.look, (first.look + last.look) * 0.5f));
}

// #1628 Orinda. The camera passes directly under a ship during the first shot after wrap.
void test_flyby_vertical() {
    const V3 target{-103.62f, 2256.18f, 0};
    V3 up{};
    const auto sample = [&](float y, float roll = 0.0f) {
        return apply_shake({target.x, y, -2932.05f}, target, roll, {}, 50, 1.0f, &up).up;
    };
    const V3 before = sample(2255.36f);
    CHECK(near(before, {0, -1, 0}));
    CHECK(near(sample(target.y), before));
    CHECK(near(sample(2257.25f), before));
    CHECK(near(sample(2257.25f, 90), {-1, 0, 0}));
    CHECK(near(sample(2257.25f), before));
    up = {};
    CHECK(near(sample(2257.25f), {0, 1, 0}));

    // Looking down along X exercises a different horizontal axis at the pole.
    up = {};
    CameraShake shake;
    CHECK(shake.start(handheld_shake(kHandheldFrames), 0, kHandheldFrames));
    V3 previous_up{1, 0, 0};
    for (float x : {-1.0f, 0.0f, 1.0f}) {
        const V3 eye{x, 0, 3000};
        CHECK(near(apply_shake(eye, {}, 0, {}, 150, 1, &up).up, {1, 0, 0}));
        const auto shaken = apply_shake(eye, {}, 0, shake, 159, 1, &up);
        CHECK(near(shaken.up, previous_up));
        CHECK(near(shaken.up, apply_shake(eye, {}, 0, shake, 159, 1, &up).up));
        previous_up = shaken.up;
    }

    // The same near miss skips over the pole at 60 Hz and samples its closest point at 144 Hz.
    const auto pass = [](int rate) {
        V3 axis{};
        for (int i = 0; i <= rate / 12; ++i) {
            const V3 eye{0.25f, 120.0f * static_cast<float>(i) / static_cast<float>(rate) - 5.0f, 3000};
            const V3 last = axis;
            apply_shake(eye, {}, 0, {}, 0, 1, &axis);
            if (i) CHECK(near(axis, last));
        }
        return axis;
    };
    CHECK(near(pass(60), pass(144)));

    // A horizontal turn through 180 degrees has no roll.
    up = {};
    for (float y : {-1.0f, 1.0f})
        CHECK(near(apply_shake({}, {0, y, 0}, 0, {}, 0, 1, &up).up, {0, 0, 1}));
}

// #568: the ranking (0x520df0), the pick (0x2cd0d0 with the +0x368 alternation), the templates and the chain.
SaliencyFeatures feat(float power = 0.0f, float health = 0.0f, float x = 0.0f) {
    SaliencyFeatures f;
    f.power = power;
    f.health = health;
    f.x = x;
    return f;
}

void test_saliency_rank() {
    const SaliencyWeights w;
    const std::vector<SaliencyFeatures> by_power = {feat(1.0f), feat(3.0f), feat(2.0f)};
    CHECK((saliency_rank(by_power, w) == std::vector<size_t>{1, 2, 0}));
    const std::vector<SaliencyFeatures> by_health = {feat(0.0f, 10.0f), feat(0.0f, 5.0f)};
    CHECK((saliency_rank(by_health, w) == std::vector<size_t>{1, 0}));  // lower health is more salient
    const std::vector<SaliencyFeatures> by_x = {feat(0.0f, 0.0f, 0.0f), feat(0.0f, 0.0f, 5.0f), feat(0.0f, 0.0f, 10.0f)};
    CHECK(saliency_rank(by_x, w).front() == 1);  // nearest the mean
    // The spread weighting: power spread 1 x weight 1 against health spread 1 x weight 1.5 (an override).
    SaliencyWeights hw = w;
    hw.health = 1.5f;
    const std::vector<SaliencyFeatures> both = {feat(1.0f, 10.0f), feat(0.0f, 0.0f)};
    CHECK((saliency_rank(both, w) == std::vector<size_t>{0, 1}));   // tie 1 : 1 keeps the order
    CHECK((saliency_rank(both, hw) == std::vector<size_t>{1, 0}));  // health wins
    CHECK(saliency_rank({}, w).empty());
}

InterestingWorld world3() {
    InterestingWorld w;
    w.type_of = [](uint32_t id) { return id >= 20 && id < 40 ? static_cast<int32_t>(id % 3) : id == 99 ? 7 : -1; };
    w.may_follow = [](uint32_t) { return true; };
    w.target = [](uint32_t) { return 0u; };
    w.candidate_ids = {20, 21, 22};
    w.candidate_types = {2, 0, 1};
    w.candidate_features = {feat(1.0f), feat(3.0f), feat(2.0f)};
    return w;
}

void test_interesting_pick() {
    UnsyncedRandom rng(5);
    InterestingWorld w = world3();
    InterestingState s;
    // first: a random object of the selection, no filter; the stored id is left alone.
    w.selection = {7, 8};
    w.type_of = [](uint32_t id) { return static_cast<int32_t>(id); };
    CHECK(interesting_pick(s, true, w, rng) && (s.current == 7 || s.current == 8) && s.type == static_cast<int32_t>(s.current));
    CHECK(s.stored == 0);
    w = world3();
    // A ranked pick that differs from the last type; with every candidate of that type, the first ranked one.
    s = {};
    CHECK(interesting_pick(s, false, w, rng) && (s.current >= 20 && s.current <= 22));
    s = {};
    s.type = 5;
    w.candidate_types = {5, 5, 5};
    CHECK(interesting_pick(s, false, w, rng) && s.current == 21);  // ranked first (power 3)
    // #1846: the ranked fallback can restart the same flyby when all the ships have the same type.
    CHECK(interesting_pick(s, false, w, rng) && s.current == 21);  // ordinary Movie Mode
    w.demo = true;
    s.stored = 20;  // validation can clear the current id before the ranked pick
    CHECK(interesting_pick(s, false, w, rng) && s.current == 22);  // next by power
    w.candidate_ids = {22};
    w.candidate_types = {5};
    w.candidate_features = {feat(2.0f)};
    CHECK(interesting_pick(s, false, w, rng) && s.current == 22);  // only subject
    w = world3();
    // The validation: a stored id that is not the current object clears it (+0x368), so no target branch.
    w.target = [](uint32_t) { return 99u; };
    bool followed = false, ranked = false;
    for (uint64_t seed = 1; seed <= 40; ++seed) {
        UnsyncedRandom r(seed);
        InterestingState a;
        a.current = 30;
        a.stored = 31;  // the previous object's id: the retail bug's second step
        CHECK(interesting_pick(a, false, w, r) && a.current != 99 && a.stored == 0);
        InterestingState b;
        b.current = 30;  // stored 0: armed from the current object, validation passes
        CHECK(interesting_pick(b, false, w, r) && b.stored == 30);
        (b.current == 99 ? followed : ranked) = true;
        if (b.current == 99) CHECK(b.type == 7);
    }
    CHECK(followed && ranked);  // the target 2/3 of the time, else a ranked candidate
    // A gone current object is cleared; nothing at all = false.
    InterestingState g;
    g.current = 5;  // type_of(5) = -1
    w.candidate_ids.clear();
    w.candidate_types.clear();
    w.candidate_features.clear();
    CHECK(!interesting_pick(g, false, w, rng) && g.current == 0);
}

InterestingObject object(V3 e, bool model = true, std::string_view name = "Corvette_X") {
    InterestingObject o;
    o.id = 42;
    o.half_extents = e;
    o.model = model;
    o.type_name = name;
    o.frame = frame_at({100.0f, 50.0f, 0.0f});
    o.locomotor = true;  // a unit; #570's structure shot takes the objects without one
    return o;
}

void test_interesting_templates() {
    UnsyncedRandom rng(9);
    // The orbit: radius 2|E| (either side), height 1.25 Ez, translate-only, 600-frame turn, length 90 + 180 t.
    const BattleCamShot o = orbit_shot(object({10.0f, 10.0f, 10.0f}), rng);
    CHECK(o.interesting && o.target == 42 && o.length == 90 && o.smoothing && near(*o.smoothing, 0.9f) && !o.handheld);
    CHECK(o.eye.size() == 1 && o.look.size() == 1);
    if (o.eye.size() == 1 && o.look.size() == 1) {
        const ShotKey& e = o.eye[0];
        CHECK(e.segment == ShotKey::Segment::Orbit && e.translate_only && e.period == 600 && near(e.ease_out, 0.25f));
        CHECK(near(std::fabs(e.where.x), 2.0f * std::sqrt(300.0f)) && near(e.where.z, 12.5f) && o.look[0].translate_only);
        // Translate-only: the offset is not turned by the object's frame.
        ObjectFrame turned = frame_at({100.0f, 50.0f, 0.0f});
        turned.axis[0] = {0.0f, 1.0f, 0.0f};
        turned.axis[1] = {-1.0f, 0.0f, 0.0f};
        CHECK(near(shot_keys_eye(o.eye, o.look, 0, turned, 0.0f), V3{100.0f + e.where.x, 50.0f, 12.5f}));
    }
    CHECK(orbit_shot(object({300.0f, 300.0f, 300.0f}), rng).length == 270);  // |E| >= 500: t = 1
    // The static shot: world eye and look, 60 frames, handheld over 60; d in [2|E|, 4|E|], up 20..45 degrees on land.
    const BattleCamShot st = static_shot(object({10.0f, 10.0f, 10.0f}), false, rng);
    CHECK(st.length == 60 && st.handheld && st.handheld_frames == 60 && st.interesting && !st.smoothing);
    if (st.eye.size() == 1 && st.look.size() == 1) {
        CHECK(!st.eye[0].attached && !st.look[0].attached && near(st.look[0].where, V3{100.0f, 50.0f, 0.0f}));
        const V3 d = st.eye[0].where - st.look[0].where;
        const float len = std::sqrt(::alamo::tactical::dot(d, d)), e = std::sqrt(300.0f);
        CHECK(len >= 2.0f * e - 0.01f && len <= 4.0f * e + 0.01f);
        const float up = std::asin(d.z / len) * 180.0f / 3.14159265f;
        CHECK(up >= 19.9f && up <= 45.1f);
    } else {
        CHECK(false);
    }
    // The fly-past: needs a model; the two frigates never get variant A; A only in space.
    BattleCamShot fp;
    CHECK(!fly_past_shot(object({10.0f, 10.0f, 10.0f}, false), true, rng, fp));
    bool a = false, b = false;
    for (int i = 0; i < 40; ++i) {
        CHECK(fly_past_shot(object({10.0f, 10.0f, 10.0f}), true, rng, fp) && fp.smoothing && near(*fp.smoothing, 0.9f));
        const bool is_b = !fp.eye.empty() && fp.eye[0].translate_only;
        (is_b ? b : a) = true;
        CHECK(is_b ? fp.length == 90 : fp.length == 240);  // t = 0: B 3 s, A 8 s
        CHECK(fly_past_shot(object({10.0f, 10.0f, 10.0f}, true, "nebulon_b_frigate"), true, rng, fp) && fp.eye[0].translate_only);
        CHECK(fly_past_shot(object({10.0f, 10.0f, 10.0f}), false, rng, fp) && fp.eye[0].translate_only);  // land: B
    }
    CHECK(a && b);
    // The dispatcher: with a model it always finds a shot (static, orbit or fly-past here).
    bool saw_static = false, saw_orbit = false, saw_fly = false;
    for (int i = 0; i < 60; ++i) {
        BattleCamShot s;
        CHECK(interesting_shot(object({10.0f, 10.0f, 10.0f}), true, InterestingCategories{}, rng, s) && s.interesting);
        if (s.length == 60) saw_static = true;
        else if (!s.eye.empty() && s.eye[0].segment == ShotKey::Segment::Orbit) saw_orbit = true;
        else saw_fly = true;
    }
    CHECK(saw_static && saw_orbit && saw_fly);
}

// #569: the ground templates. The object sits at (100, 50, 0), turned 90 degrees (its +X is world +Y).
InterestingObject ground(V3 e, bool locomotor = true, bool flying = false) {
    InterestingObject o = object(e);
    o.locomotor = locomotor;
    o.flying = flying;
    o.frame.axis[0] = {0.0f, 1.0f, 0.0f};
    o.frame.axis[1] = {-1.0f, 0.0f, 0.0f};
    return o;
}

void test_ground_templates() {
    UnsyncedRandom rng(5);
    const InterestingObject o = ground({4.0f, 2.0f, 10.0f});
    // The push-in: world eye keys from the start's frame, attached look keys, n = 120..150, h = 1.5..2.0, noise over n.
    for (int i = 0; i < 20; ++i) {
        UnsyncedRandom replay = rng;  // the draws in retail's order: n, h, then the side (nonzero = +1)
        const int32_t n = replay.range(120, 150);
        const float hh = static_cast<float>(replay.range(30, 40)) / 20.0f;
        const float side = replay.range(0, 1) != 0 ? 1.0f : -1.0f;
        BattleCamShot s;
        CHECK(push_in_shot(o, rng, s) && s.interesting && s.target == 42 && !s.smoothing);
        CHECK(s.length == n && near(s.eye.empty() ? V3{} : s.eye[0].where, V3{96.0f, 50.0f + 8.0f * side, 20.0f * hh}));
        CHECK(s.length >= 120 && s.length <= 150 && s.handheld && s.handheld_frames == s.length);
        if (s.eye.size() != 2 || s.look.size() != 2) {
            CHECK(false);
            continue;
        }
        CHECK(!s.eye[0].attached && !s.eye[1].attached && s.look[0].attached && s.look[1].attached);
        CHECK(s.eye[0].frame == 0 && s.eye[1].frame == s.length && s.look[1].frame == s.length);
        CHECK(s.eye[0].segment == ShotKey::Segment::Spline && near(s.eye[0].ease_out, 0.25f) && near(s.eye[1].ease_in, 0.25f));
        // Eye 1 = M (2s Ex, 2 Ey, 2h Ez): x = 100 - 2 Ey = 96, y = 50 + 2s Ex = 50 +- 8, z = 2h Ez = 30..40.
        const V3 a = s.eye[0].where, b = s.eye[1].where;
        CHECK(near(a.x, 96.0f) && near(std::fabs(a.y - 50.0f), 8.0f) && a.z >= 29.99f && a.z <= 40.01f);
        const float h = a.z / 20.0f;  // 2h Ez = 20 h
        CHECK(near(b.x, 96.0f) && near(std::fabs(b.y - 50.0f), 4.0f) && near(b.z, h * 10.0f));
        CHECK(near(s.look[0].where, V3{0.0f, 0.0f, 0.25f * h * 10.0f}) && near(s.look[1].where, V3{0.0f, -4.0f, 0.1f * h * 10.0f}));
        CHECK(near(s.look[0].ease_out, 0.25f) && near(s.look[1].ease_in, 0.25f) && s.look[0].frame == 0 && near(s.eye[0].ease_in, 0.0f));
        CHECK(s.eye[1].segment == ShotKey::Segment::Spline && s.look[0].segment == ShotKey::Segment::Spline &&
              s.look[1].segment == ShotKey::Segment::Spline && near(s.eye[1].ease_out, 0.0f));
    }
    BattleCamShot none;
    CHECK(!push_in_shot(object({4.0f, 2.0f, 10.0f}, false), rng, none));
    // The drive-by: every eye key a world point; length 2n (120..180); three variants; no noise, smoothing inherited.
    bool seen[3] = {false, false, false};
    for (int i = 0; i < 60; ++i) {
        UnsyncedRandom replay = rng;  // n, the side (zero = +1), then the variant
        const int32_t n = replay.range(60, 90);
        const float side = replay.range(0, 1) == 0 ? 1.0f : -1.0f;
        const int32_t variant = replay.range(0, 2);
        BattleCamShot s;
        CHECK(drive_by_shot(o, rng, s) && !s.handheld && !s.smoothing && s.length == 2 * n);
        if (s.eye.size() == 2) {  // eye 1: world y = 50 + side x (2 Ex in variant 2, else 3 Ex)
            const float ex = variant == 2 ? 8.0f : 12.0f;
            CHECK(near(s.eye[0].where.y, 50.0f + side * ex) && s.eye[0].segment == ShotKey::Segment::Spline);
            CHECK((variant == 2) == !s.look[0].attached && near(s.eye[0].ease_out, 0.0f));
        }
        CHECK(s.length >= 120 && s.length <= 180 && s.length % 2 == 0);
        if (s.eye.size() != 2 || s.look.size() != 2) {
            CHECK(false);
            continue;
        }
        CHECK(!s.eye[0].attached && !s.eye[1].attached && s.eye[1].frame == s.length && near(s.eye[1].ease_in, 0.25f));
        if (!s.look[0].attached) {  // variant 2: 7 up, the look on M (0, 0, 30) -> M (0, 0, 20)
            seen[2] = true;
            CHECK(near(s.eye[0].where.z, 7.0f) && near(s.eye[1].where.z, 7.0f) && near(s.eye[0].where.x, 106.0f));
            CHECK(near(s.look[0].where, V3{100.0f, 50.0f, 30.0f}) && near(s.look[1].where, V3{100.0f, 50.0f, 20.0f}));
            CHECK(near(s.look[1].ease_out, 0.25f) && near(s.look[0].ease_out, 0.25f) && near(s.eye[1].where.x, 104.0f));
        } else if (near(s.look[0].where, V3{0.0f, -2.0f, 0.0f})) {  // variant 1: from behind, H = clamp(5 Ez, 50, 125)
            seen[1] = true;
            CHECK(near(s.eye[0].where, V3{106.0f, s.eye[0].where.y, 50.0f}) && near(std::fabs(s.eye[0].where.y - 50.0f), 12.0f));
            CHECK(near(s.eye[1].where.z, 10.0f) && near(s.look[1].where, V3{}) && near(s.look[1].ease_in, 0.25f));
            CHECK(near(s.eye[1].where.x, 102.0f) && near(s.look[0].ease_out, 0.25f));
        } else {  // variant 0: from ahead, the look drifts to (0, -3 Ey, 0)
            seen[0] = true;
            CHECK(near(s.eye[0].where.x, 96.0f) && near(s.eye[0].where.z, 50.0f) && near(s.eye[1].where.x, 100.0f));
            CHECK(near(s.look[0].where, V3{}) && near(s.look[1].where, V3{0.0f, -6.0f, 0.0f}));
        }
    }
    CHECK(seen[0] && seen[1] && seen[2]);
    InterestingObject flat = ground({4.0f, 2.0f, 4.0f});  // 5 Ez = 20: H at its floor, 50
    for (int i = 0; i < 20; ++i) {
        BattleCamShot t;
        if (drive_by_shot(flat, rng, t) && t.look[0].attached) CHECK(near(t.eye[0].where.z, 50.0f));
    }
    InterestingObject tall = ground({4.0f, 2.0f, 40.0f});
    BattleCamShot t;
    for (int i = 0; i < 20; ++i)
        if (drive_by_shot(tall, rng, t) && t.look[0].attached) CHECK(near(t.eye[0].where.z, 125.0f));  // H capped at 125
    // The land flyer: a fixed world eye beside it, the look held on it, n = 60..90.
    BattleCamShot f;
    UnsyncedRandom replay = rng;  // n, then the side (zero = +1)
    const int32_t fn = replay.range(60, 90);
    const float fside = replay.range(0, 1) == 0 ? 1.0f : -1.0f;
    CHECK(land_flying_shot(ground({4.0f, 2.0f, 10.0f}, true, true), rng, f) && f.length == fn && !f.handheld);
    if (f.eye.size() == 1 && f.look.size() == 1) {
        CHECK(f.eye[0].segment == ShotKey::Segment::Hold && !f.eye[0].attached && near(f.eye[0].where.x, 102.0f));
        CHECK(near(f.eye[0].where.y, 50.0f + 4.0f * fside) && near(f.eye[0].where.z, 10.0f) && near(f.look[0].where, V3{}));
        CHECK(f.look[0].attached && f.look[0].segment == ShotKey::Segment::Hold && near(f.look[0].ease_out, 0.25f));
    } else {
        CHECK(false);
    }
}

void test_ground_dispatch() {
    UnsyncedRandom rng(11);
    InterestingCategories c;
    const auto infantry = [&] {
        InterestingObject o = ground({4.0f, 2.0f, 10.0f});
        o.category = c.infantry;
        return o;
    };
    for (int i = 0; i < 20; ++i) {
        BattleCamShot s;  // step 5: infantry always takes the push-in (it never fails with a model)
        CHECK(interesting_shot(infantry(), false, c, rng, s) && s.handheld && s.length >= 120 && s.length <= 150 &&
              s.eye.size() == 2 && !s.eye[0].attached);
    }
    // A vehicle: the static shot a quarter of the time (step 6), otherwise the drive-by (step 9).
    bool saw_static = false, saw_drive = false;
    for (int i = 0; i < 60; ++i) {
        InterestingObject o = ground({40.0f, 20.0f, 10.0f});
        o.category = c.vehicle;
        BattleCamShot s;
        CHECK(interesting_shot(o, false, c, rng, s));
        if (s.length == 60 && s.eye.size() == 1) saw_static = true;
        else if (s.eye.size() == 2 && !s.eye[0].attached && !s.handheld) saw_drive = true;
        else CHECK(false);
    }
    CHECK(saw_static && saw_drive);
    // Step 11 on land, no category: a flyer gets the flying shot; small (|E| < 30) the push-in, large the drive-by.
    bool fly = false, push = false, drive = false;
    for (int i = 0; i < 60; ++i) {
        BattleCamShot s;
        CHECK(interesting_shot(ground({4.0f, 2.0f, 10.0f}, true, true), false, c, rng, s));
        if (s.eye.size() == 1 && s.eye[0].segment == ShotKey::Segment::Hold && !s.eye[0].attached && s.length != 60) fly = true;
        CHECK(interesting_shot(ground({4.0f, 2.0f, 10.0f}), false, c, rng, s));
        if (s.handheld && s.length >= 120) push = true;
        CHECK(interesting_shot(ground({40.0f, 20.0f, 10.0f}), false, c, rng, s));
        if (!s.handheld && s.eye.size() == 2 && !s.eye[0].attached) drive = true;
        // In space the size test is skipped: the orbit or the fly-past.
        CHECK(interesting_shot(ground({4.0f, 2.0f, 10.0f}), true, c, rng, s));
        CHECK(s.length == 60 || (!s.eye.empty() && (s.eye[0].segment == ShotKey::Segment::Orbit || s.smoothing)));
    }
    CHECK(fly && push && drive);
    // A flyer in space tries the flying shot too (step 11 comes before the land test).
    bool space_fly = false;
    for (int i = 0; i < 40; ++i) {
        BattleCamShot s;
        CHECK(interesting_shot(ground({4.0f, 2.0f, 10.0f}, true, true), true, c, rng, s));
        if (s.eye.size() == 1 && s.eye[0].segment == ShotKey::Segment::Hold && s.length != 60) space_fly = true;
    }
    CHECK(space_fly);
    // No locomotor: the static shot or (#570, step 10) the structure shot, never the ground templates.
    for (int i = 0; i < 40; ++i) {
        BattleCamShot s;
        CHECK(interesting_shot(ground({4.0f, 2.0f, 10.0f}, false), false, c, rng, s));
        CHECK(s.length == 60 || (s.eye.size() == 2 && s.eye[0].attached && near(s.eye[0].ease_in, 0.25f) && !s.smoothing));
    }
    // Without a model the push-in and the fly-past fail: the static shot or the orbit, else no shot at all.
    bool failed = false, found = false;
    for (int i = 0; i < 40; ++i) {
        InterestingObject o = ground({4.0f, 2.0f, 10.0f});
        o.model = false;
        BattleCamShot s;
        if (interesting_shot(o, false, c, rng, s)) {
            found = true;
            CHECK(s.length == 60 || s.eye[0].segment == ShotKey::Segment::Orbit);
        } else {
            failed = true;
        }
    }
    CHECK(failed && found);
}

constexpr float kDegToRad = 3.14159265358979f / 180.0f;

// #570: keys on a second object. The shot's object at (100, 50, 0), its target at (200, 50, 0) facing +Y.
InterestingObject with_target(bool model = true, V3 at = {200.0f, 50.0f, 0.0f}, V3 facing = {0.0f, 1.0f, 0.0f}) {
    InterestingObject o = object({10.0f, 4.0f, 6.0f});
    o.combat_target.id = 77;
    o.combat_target.model = model;
    o.combat_target.half_extents = {8.0f, 2.0f, 3.0f};
    o.combat_target.frame = frame_at(at);
    o.combat_target.frame.axis[0] = facing;
    o.combat_target.frame.axis[1] = {-facing.y, facing.x, 0.0f};
    return o;
}

void test_second_anchor() {
    ShotKey a;
    a.attached = true;
    a.where = {1.0f, 0.0f, 0.0f};
    ShotKey b = a;
    b.on_second = true;
    KeyAnchors an{frame_at({10.0f, 0.0f, 0.0f}), 1.0f, frame_at({50.0f, 0.0f, 0.0f}), 2.0f};
    CHECK(near(shot_key_position(a, an), V3{11.0f, 0.0f, 1.0f}) && near(shot_key_position(b, an), V3{51.0f, 0.0f, 2.0f}));
    // The look moves from the first object to the second over the segment.
    a.frame = 0;
    b.frame = 10;
    a.segment = ShotKey::Segment::Linear;
    const std::vector<ShotKey> look{a, b};
    CHECK(near(shot_keys_look(look, 10, an), V3{51.0f, 0.0f, 2.0f}) && near(shot_keys_look(look, 5, an), V3{31.0f, 0.0f, 1.5f}));
    // The one-frame form puts every key on that frame.
    CHECK(near(shot_keys_look(look, 10, frame_at({10.0f, 0.0f, 0.0f}), 1.0f), V3{11.0f, 0.0f, 1.0f}));
}

void test_structure_shot() {
    UnsyncedRandom rng(3);
    for (int i = 0; i < 20; ++i) {
        UnsyncedRandom replay = rng;  // n, then sx and sy (zero = +1)
        const int32_t n = replay.range(60, 90);
        const float sx = replay.range(0, 1) == 0 ? 1.0f : -1.0f, sy = replay.range(0, 1) == 0 ? 1.0f : -1.0f;
        const bool target = i % 2 == 0;
        InterestingObject o = target ? with_target() : object({10.0f, 4.0f, 6.0f});
        o.locomotor = false;
        const BattleCamShot s = structure_shot(o, rng);
        CHECK(s.interesting && !s.handheld && !s.smoothing && s.length == (target ? 2 * n : n));
        CHECK(s.look.size() == (target ? 2u : 1u) && s.second == (target ? 77u : 0u));
        if (s.eye.size() != 2 || s.look.empty()) {
            CHECK(false);
            continue;
        }
        CHECK(near(s.eye[0].where, V3{10.0f * sx, 4.0f * sy, 12.0f}) && near(s.eye[1].where, V3{20.0f * sx, 8.0f * sy, 18.0f}));
        CHECK(s.eye[1].frame == n && s.eye[0].attached && near(s.eye[0].ease_out, 0.25f) && near(s.eye[1].ease_in, 0.25f));
        CHECK(s.look[0].attached && !s.look[0].on_second && near(s.look[0].ease_out, 0.25f));
        if (target) CHECK(s.look[1].on_second && s.look[1].frame == n && near(s.look[1].ease_out, 0.25f) && near(s.look[1].ease_in, 0.0f));
        CHECK(s.eye[0].frame == 0 && near(s.eye[0].ease_in, 0.25f) && near(s.eye[1].ease_out, 0.25f));
        CHECK(rng.range(0, 1000000) == replay.range(0, 1000000));  // no other draw
    }
}

void test_attack_run() {
    UnsyncedRandom rng(4);
    const auto replay_draws = [](UnsyncedRandom& r, int32_t& t, float& y1, float& y2, float (&a)[3], int32_t& rz, int32_t& rx) {
        t = r.range(90, 120);
        y1 = static_cast<float>(r.range(5, 10)) * 4.0f;
        y2 = -static_cast<float>(r.range(5, 10)) * 4.0f;
        for (float& v : a) v = static_cast<float>(r.range(0, 360)) * kDegToRad * kDegToRad;  // retail's double conversion
        rz = r.range(1, 7);
        rx = r.range(1, 7);
    };
    for (int i = 0; i < 10; ++i) {
        UnsyncedRandom replay = rng;
        int32_t t, rz, rx;
        float y1, y2, a[3];
        replay_draws(replay, t, y1, y2, a, rz, rx);
        BattleCamShot s;
        CHECK(attack_run_shot(with_target(), rng, s));  // dead ahead, heading 90 degrees apart
        CHECK(rng.range(0, 1000000) == replay.range(0, 1000000));  // no other draw
        CHECK(s.length == 2 * t && s.handheld && s.handheld_frames == 2 * t && s.smoothing && near(*s.smoothing, 0.9f));
        CHECK(s.second == 77 && s.eye.size() == 3 && s.look.size() == 2);
        if (s.eye.size() != 3 || s.look.size() != 2) continue;
        const float m = 10.0f;  // max(Ex, Ez)
        CHECK(near(s.eye[0].where, V3{static_cast<float>(rx) * m * std::sin(a[0]), y1, static_cast<float>(rz) * m * std::cos(a[0])}) && near(s.eye[0].ease_out, 0.25f));
        CHECK(s.eye[1].frame == t && near(s.eye[1].where, V3{std::sin(a[1]) * 10.0f, (y1 + y2) * 0.5f, std::cos(a[1]) * 6.0f}));
        CHECK(!s.eye[1].on_second && near(s.eye[1].ease_out, 0.0f) && near(s.eye[1].ease_in, 0.0f));
        CHECK(s.eye[2].on_second && s.eye[2].frame == 2 * t && near(s.eye[2].where, V3{0.0f, -3.0f, 6.0f}) && near(s.eye[2].ease_in, 0.5f));
        CHECK(!s.look[0].on_second && near(s.look[0].ease_out, 0.25f) && s.look[1].on_second && s.look[1].frame == 2 * t);
        CHECK(near(s.look[1].ease_in, 0.25f) && near(s.look[1].where, V3{}));
        CHECK(a[0] <= 6.3f * kDegToRad + 1e-4f);  // the angles stay within 6.3 degrees
    }
    // Failures still make every draw: no target, no model, a similar heading, outside the cone.
    const InterestingObject fails[] = {object({10.0f, 4.0f, 6.0f}), with_target(false),
                                       with_target(true, {200.0f, 50.0f, 0.0f}, {1.0f, 0.0f, 0.0f}),  // 0 degrees apart
                                       with_target(true, {100.0f, 150.0f, 0.0f})};                    // 90 off the nose
    for (const InterestingObject& o : fails) {
        UnsyncedRandom replay = rng;
        int32_t t, rz, rx;
        float y1, y2, a[3];
        replay_draws(replay, t, y1, y2, a, rz, rx);
        BattleCamShot s;
        CHECK(!attack_run_shot(o, rng, s) && rng.range(0, 1000000) == replay.range(0, 1000000));
    }
    // The object facing +Y (yaw 90) with the target ahead of it, heading -X: 180 degrees apart.
    InterestingObject north = with_target(true, {100.0f, 150.0f, 0.0f}, {-1.0f, 0.0f, 0.0f});
    north.frame.axis[0] = {0.0f, 1.0f, 0.0f};
    north.frame.axis[1] = {-1.0f, 0.0f, 0.0f};
    BattleCamShot ns;
    CHECK(attack_run_shot(north, rng, ns));
    north.combat_target.frame.position = {100.0f, -50.0f, 0.0f};  // behind it: outside the cone
    CHECK(!attack_run_shot(north, rng, ns));
    // The 30-degree cone off the nose: 29 degrees is inside, 31 outside.
    const float c29 = 29.0f * kDegToRad, c31 = 31.0f * kDegToRad;
    CHECK(attack_run_shot(with_target(true, {100.0f + 100.0f * std::cos(c29), 50.0f + 100.0f * std::sin(c29), 0.0f}), rng, ns));
    CHECK(!attack_run_shot(with_target(true, {100.0f + 100.0f * std::cos(c31), 50.0f + 100.0f * std::sin(c31), 0.0f}), rng, ns));
    BattleCamShot s;  // up to 80 degrees apart is a similar heading
    const float r80 = 79.5f * kDegToRad, r81 = 80.5f * kDegToRad;
    CHECK(!attack_run_shot(with_target(true, {200.0f, 50.0f, 0.0f}, {std::cos(r80), std::sin(r80), 0.0f}), rng, s));
    CHECK(attack_run_shot(with_target(true, {200.0f, 50.0f, 0.0f}, {std::cos(r81), std::sin(r81), 0.0f}), rng, s));
}

void test_fighter_chase() {
    UnsyncedRandom rng(6);
    bool saw_a = false, saw_b = false;
    for (int i = 0; i < 40; ++i) {
        UnsyncedRandom replay = rng;  // the side (zero: behind), the angle, the variant, then its draws
        const int32_t deg = replay.range(0, 1) == 0 ? replay.range(135, 225) : replay.range(-45, 45);
        const float c = std::cos(static_cast<float>(deg) * kDegToRad), sn = std::sin(static_cast<float>(deg) * kDegToRad);
        const bool a = replay.range(0, 1) == 0;
        const float e = std::sqrt(100.0f + 16.0f + 36.0f);
        const BattleCamShot s = fighter_chase_shot(object({10.0f, 4.0f, 6.0f}), rng);
        CHECK(s.smoothing && near(*s.smoothing, 0.99f) && s.handheld && s.handheld_frames == s.length && s.interesting);
        CHECK(s.look.size() == 1 && s.look[0].segment == ShotKey::Segment::Hold && s.look[0].attached && s.eye.size() == 2);
        CHECK(!s.look.empty() && near(s.look[0].ease_out, 0.1f));
        if (s.eye.size() != 2) continue;
        if (a) {
            saw_a = true;
            const int32_t n = replay.range(2 * kCinematicFps, 4 * kCinematicFps);
            const float sgn = replay.range(0, 1) != 0 ? -1.0f : 1.0f;
            const float y1 = replay.rangef(3.0f, 7.0f) * sgn * e, y2 = replay.rangef(2.0f, 9.0f) * sgn * e;
            CHECK(s.length == n && near(s.eye[0].where, V3{6.0f * e * c, y1, 6.0f * e * sn}) && near(s.eye[1].where, V3{6.0f * e * c, y2, 6.0f * e * sn}));
        } else {
            saw_b = true;
            const float y1 = -replay.rangef(6.0f, 8.0f) * e, y2 = replay.rangef(2.0f, 4.0f) * e;
            CHECK(s.length == 4 * kCinematicFps && near(s.eye[0].where, V3{3.0f * e * c, y1, 3.0f * e * sn}));
            CHECK(near(s.eye[1].where, V3{3.0f * e * c, y2, 3.0f * e * sn}));
        }
        CHECK(s.eye[1].frame == s.length && near(s.eye[0].ease_out, 0.1f) && near(s.eye[1].ease_out, 0.1f));
        CHECK(rng.range(0, 1000000) == replay.range(0, 1000000));
    }
    CHECK(saw_a && saw_b);
}

void test_follow_dispatch() {
    UnsyncedRandom rng(8);
    InterestingCategories c;
    const auto cat = [](InterestingObject o, uint64_t m) {
        o.category = m;
        return o;
    };
    for (int i = 0; i < 20; ++i) {  // step 4: a fighter always gets the chase
        BattleCamShot s;
        CHECK(interesting_shot(cat(object({10.0f, 4.0f, 6.0f}), c.fighter), true, c, rng, s) && s.smoothing && near(*s.smoothing, 0.99f));
    }
    // A frigate with a target in its cone: the static shot (1/4) or the attack run; never the orbit / fly-past.
    bool run = false;
    for (int i = 0; i < 40; ++i) {
        BattleCamShot s;
        CHECK(interesting_shot(cat(with_target(), c.frigate), true, c, rng, s));
        if (s.length == 60) continue;
        CHECK(s.eye.size() == 3 && s.second == 77);
        run = true;
    }
    CHECK(run);
    // A corvette: the static shot, the attack run or the chase; with no target the run fails and the chase is not
    // tried again, so it falls to the orbit / fly-past.
    bool chase = false, attack = false, fell = false;
    for (int i = 0; i < 80; ++i) {
        BattleCamShot s;
        UnsyncedRandom replay = rng;  // step 6's draw, then step 7's coin: zero is the attack run, one the chase
        const bool static_shot_drawn = replay.range(0, 3) == 0;
        const bool coin_attack = !static_shot_drawn && replay.range(0, 1) == 0;
        CHECK(interesting_shot(cat(with_target(), c.corvette), true, c, rng, s));
        if (static_shot_drawn) CHECK(s.length == 60);
        else if (coin_attack) CHECK(s.eye.size() == 3 && s.second == 77);
        else CHECK(s.smoothing && near(*s.smoothing, 0.99f));
        if (s.smoothing && near(*s.smoothing, 0.99f)) chase = true;
        if (s.eye.size() == 3) attack = true;
        CHECK(interesting_shot(cat(object({10.0f, 4.0f, 6.0f}), c.corvette), true, c, rng, s));
        if (!s.eye.empty() && (s.eye[0].segment == ShotKey::Segment::Orbit || s.eye[0].translate_only ||
                               (s.eye.size() == 2 && !s.eye[0].attached)))
            fell = true;
    }
    CHECK(chase && attack && fell);
}

BattleCamShot timed(uint32_t id, int32_t length, std::optional<float> smoothing = std::nullopt) {
    UnsyncedRandom r(1);
    BattleCamShot s = static_shot(object({10.0f, 10.0f, 10.0f}), false, r);
    s.target = id;
    s.length = length;
    s.smoothing = smoothing;
    return s;
}

// #1628: the same straight flyby sampled at two refresh rates. A second query by
// the listener must not advance the camera. The next shot starts exactly on its key.
void test_menu_flyby() {
    const auto track = [](int hz) {
        World w;
        BattleCam cam;
        w.interesting = {timed(1, 120, 0.9f), timed(2, 60, 0.9f)};
        CHECK(cam.movie_key_up({}, w.picks()));
        std::vector<V3> checkpoints;
        float previous = 0.0f, heading = 0.0f;
        for (int i = 0; i <= hz * 3; ++i) {
            const float frame = 30.0f * static_cast<float>(i) / static_cast<float>(hz);
            const V3 key{4.0f * frame, -200.0f, 40.0f};
            const V3 eye = cam.smooth_eye(key, frame, true);
            CHECK(near(eye, cam.smooth_eye(key, frame, true)));
            const float angle = std::atan2(eye.x, -eye.y);
            const float dt = 1.0f / static_cast<float>(hz);
            CHECK(eye.x >= previous && eye.x - previous <= 120.01f * dt);
            CHECK(angle >= heading && angle - heading <= 0.61f * dt);
            previous = eye.x;
            heading = angle;
            if (i % (hz / 12) == 0) checkpoints.push_back(eye);
        }
        CHECK(previous > 310.0f);
        CHECK(cam.tick(120, false, w.picks()) == 0 && cam.shot().target == 2);
        const V3 start{-15.0f, 4.0f, 2.0f};
        CHECK(near(cam.smooth_eye(start, 0.0f, true), start));
        return checkpoints;
    };
    const auto slow = track(60), fast = track(144);
    CHECK(slow.size() == fast.size());
    for (size_t i = 0; i < slow.size(); ++i) CHECK(near(slow[i], fast[i]));
}

// A newly visible target can move the look key across the sky in one tick.
// The listener and the renderer must see the same turn, even between ticks.
void test_flyby_turn() {
    const auto track = [](int hz) {
        FlybyPath path;
        std::vector<CinematicPose> checkpoints;
        float heading = 0.0f;
        V3 previous{};
        for (int i = 0; i <= hz * 2; ++i) {
            const int tick = 1 + i * 30 / hz;
            const float alpha = static_cast<float>(i * 30 % hz) / static_cast<float>(hz);
            const V3 eye{static_cast<float>(tick - 1), 0.0f, 0.0f};
            const V3 look = eye + (tick < 5 ? V3{100.0f, 0.0f, 0.0f} : V3{0.0f, 6000.0f, 0.0f});
            const auto pose = path.sample(tick, alpha, eye, look);
            const auto repeat = path.sample(tick, alpha, eye, look);
            CHECK(near(pose.eye, repeat.eye) && near(pose.look, repeat.look));
            const V3 delta = pose.look - pose.eye;
            const float angle = std::atan2(delta.y, delta.x);
            CHECK(angle >= heading - 0.0001f && angle - heading < 1.7f / static_cast<float>(hz));
            CHECK(pose.eye.x >= previous.x && pose.eye.x - previous.x < 30.1f / static_cast<float>(hz));
            previous = pose.eye;
            heading = angle;
            if (i % (hz / 12) == 0) checkpoints.push_back(pose);
        }
        CHECK(heading > 1.57f && previous.x > 58.0f);
        return checkpoints;
    };
    const auto slow = track(60), fast = track(144);
    CHECK(slow.size() == fast.size());
    for (size_t i = 0; i < slow.size(); ++i) {
        CHECK(near(slow[i].eye, fast[i].eye));
        CHECK(near(slow[i].look, fast[i].look));
    }
    // A departing hull on Bilbringi released a 147-unit clearance push in one tick.
    FlybyPath release;
    float x = 147.0f;
    for (int tick = 0; tick <= 10; ++tick) {
        const auto sample = release.sample(tick, 1.0f, {}, {0, 500, 0}, {tick == 0 ? 147.0f : 0.0f, 0, 0});
        CHECK(sample.eye.x <= x && x - sample.eye.x <= 30.0f);
        x = sample.eye.x;
    }
    CHECK(x == 0.0f);

    // Orinda's wide orbit travels 80 units per tick without a hull push.
    FlybyPath orbit;
    for (int tick = 0; tick <= 100; ++tick) {
        const auto sample = orbit.sample(tick, 1.0f, {80.0f * static_cast<float>(tick), 0, 0}, {0, 6000, 0});
        CHECK(near(sample.eye.x, 80.0f * static_cast<float>(tick)));
    }
}

// A drawn snapshot can lose the subject before the next tactical tick ends the shot.
void test_flyby_subject_loss() {
    World w;
    BattleCam cam;
    BattleCamShot shot = timed(1, 30);
    ShotKey eye, look;
    eye.attached = look.attached = true;
    eye.where = {0.0f, -100.0f, 0.0f};
    eye.segment = ShotKey::Segment::Linear;
    look.on_second = true;
    shot.second = 3;
    shot.look = {look};
    shot.eye = {eye, eye};
    shot.eye.back().frame = 30;
    shot.eye.back().where.x = 30.0f;
    w.interesting = {shot, timed(2, 30)};
    CHECK(cam.movie_key_up({}, w.picks()));
    KeyAnchors anchors{frame_at({10.0f, 0.0f, 0.0f}), 2.0f, frame_at({500.0f, 0.0f, 0.0f}), 7.0f};
    anchors.hardpoint = frame_at({15.0f, 0.0f, 0.0f});
    CHECK(cam.resolve_anchors(anchors, true));
    const auto before = sample_battle_shot(cam.shot(), anchors, 0, 1.0f);
    KeyAnchors next{frame_at({11.0f, 0.0f, 0.0f}), 2.0f};
    next.hardpoint = anchors.hardpoint;
    CHECK(cam.resolve_anchors(next, true) && next.second.valid);
    const auto during = sample_battle_shot(cam.shot(), next, 1, 1.0f);
    CHECK(near(next.second.position, anchors.second.position) && next.z_second == 7.0f);
    KeyAnchors missing{};
    CHECK(!cam.resolve_anchors(missing, false));
    CHECK(cam.resolve_anchors(missing, true) && missing.second.valid);
    const auto after = sample_battle_shot(cam.shot(), missing, 2, 1.0f);
    CHECK(near(during.eye - before.eye, {2.0f, 0.0f, 0.0f}));
    CHECK(near(after.eye - during.eye, {1.0f, 0.0f, 0.0f}));
    const auto heading = [](const CinematicPose& pose) {
        return std::atan2(pose.look.y - pose.eye.y, pose.look.x - pose.eye.x);
    };
    CHECK(std::abs(heading(during) - heading(before)) < 0.001f);
    CHECK(std::abs(heading(after) - heading(during)) < 0.001f);
    CHECK(missing.first.valid && near(missing.first.position, next.first.position) && missing.z_first == 2.0f);
    CHECK(near(missing.hardpoint.position, anchors.hardpoint.position));
    CHECK(near(missing.second.position, anchors.second.position));
    CHECK(cam.tick(30, false, w.picks()) == 0 && cam.shot().target == 2);
    KeyAnchors fresh{};
    CHECK(!cam.resolve_anchors(fresh, true));
    CHECK(!fresh.first.valid && !fresh.second.valid);
}

void test_interesting_chain() {
    World w;
    BattleCamGates g;
    BattleCam cam;
    // No clash: Movie Mode starts the interesting-object shot on the selection (first = true).
    w.interesting = {timed(1, 60, 0.9f), timed(2, 30), timed(3, 30)};
    CHECK(cam.movie_key_up(g, w.picks()) && cam.state() == State::Movie && cam.shot().target == 1);
    CHECK(w.interesting_first.size() == 1 && w.interesting_first[0]);
    CHECK(cam.terrain_clamp());  // 0x4a53f0 step 2: every generated shot sets the sticky land clamp
    CHECK(cam.tick(30, false, w.picks()) == 30 && cam.shot().target == 1);
    // Expiry: held key or Tab freezes the last frame.
    CHECK(cam.key_down(Key::MovieMode, g, w.picks()) && cam.tick(60, false, w.picks()) == 30 && cam.shot().target == 1);
    CHECK(!cam.movie_key_up(g, BattleCamPicks{}) && cam.shot().target == 1);  // released, nothing new to pick: runs on
    CHECK(cam.tick(61, true, w.picks()) == 30 && cam.shot().target == 1);
    // Released: the chain picks the next object (first = false); the smoothing carries over (unset on the new shot).
    const uint32_t serial = cam.serial();
    CHECK(cam.tick(61, false, w.picks()) == 0 && cam.shot().target == 2 && cam.serial() == serial + 1);
    CHECK(w.interesting_first.size() == 2 && !w.interesting_first[1]);
    CHECK(near(cam.smooth_eye({0.0f, 0.0f, 0.0f}, 0), {0.0f, 0.0f, 0.0f}) && near(cam.smooth_eye({100.0f, 0.0f, 0.0f}, 1), {10.0f, 0.0f, 0.0f}));
    // A key up in state 3 also moves to the next interesting object.
    CHECK(cam.movie_key_up(g, w.picks()) && cam.shot().target == 3);
    // A clash comes first in the chain.
    w.clashes = {4};
    CHECK(cam.tick(30, false, w.picks()) == 0 && cam.shot().clash == 4 && !cam.shot().interesting);
    CHECK(cam.tick(5000, false, w.picks()) == 5000 && cam.active());  // the clash shot has no length
    // The clash ends: the run is still on an interesting object (+0x360 outlives the clash shot), so it picks another.
    w.clashes.clear();
    w.interesting = {timed(7, 30)};
    cam.clash_ended(w.picks());
    CHECK(cam.active() && cam.shot().target == 7 && cam.shot().interesting);
    // Nothing left: the expiry stops the cam (End_Cinematic_Mode), which resets the smoothing.
    w.clashes.clear();
    w.interesting = {timed(5, 10)};
    cam.stop();
    CHECK(cam.movie_key_up(g, w.picks()) && cam.shot().target == 5);
    CHECK(cam.tick(10, false, w.picks()) == 0 && !cam.active());
    // b_camera_t starts it too (first = true).
    w.interesting = {timed(6, 10)};
    cam.toggle(g, w.picks());
    CHECK(cam.active() && cam.shot().target == 6 && w.interesting_first.back());
}

// #571 0x2cd0d0: the hardpoint draw after a ranked pick. Hardpoint 2 of 3 is the only ready one.
void test_hardpoint_pick() {
    InterestingWorld w = world3();
    w.hardpoint_count = [](uint32_t) { return 3u; };
    w.hardpoint_ready = [](uint32_t, uint32_t hp) { return hp == 2; };
    bool none = false, two = false;
    for (uint64_t seed = 1; seed <= 60; ++seed) {
        UnsyncedRandom r(seed);
        InterestingState s;
        s.hardpoint = 1;  // +0x378 is reset to -1 at the top of every pick
        CHECK(interesting_pick(s, false, w, r));
        CHECK(s.hardpoint == -1 || s.hardpoint == 2);
        (s.hardpoint == 2 ? two : none) = true;
    }
    CHECK(none && two);
    // The selection pick and the target branch never draw a hardpoint.
    UnsyncedRandom rng(3);
    InterestingState s;
    s.hardpoint = 2;
    w.selection = {7};
    CHECK(interesting_pick(s, true, w, rng) && s.current == 7 && s.hardpoint == -1);
    w.target = [](uint32_t) { return 99u; };
    for (uint64_t seed = 1; seed <= 20; ++seed) {
        UnsyncedRandom r(seed);
        InterestingState b;
        b.current = 30;
        CHECK(interesting_pick(b, false, w, r));
        if (b.current == 99) CHECK(b.hardpoint == -1);
    }
    // RNG cost: no hardpoints = the 0..3 draw only, the same as a world without the hooks.
    w = world3();
    InterestingWorld bare = world3();
    w.hardpoint_count = [](uint32_t) { return 0u; };
    for (uint64_t seed = 1; seed <= 10; ++seed) {
        UnsyncedRandom a(seed), b(seed);
        InterestingState sa, sb;
        CHECK(interesting_pick(sa, false, w, a) && interesting_pick(sb, false, bare, b) && sa.current == sb.current);
        CHECK(a.range(0, 1000000) == b.range(0, 1000000));
    }
    // One ready hardpoint: a hit costs one more draw (rand(0, 0)) after the 0..3 draw.
    w.hardpoint_count = [](uint32_t) { return 1u; };
    w.hardpoint_ready = [](uint32_t, uint32_t) { return true; };
    for (uint64_t seed = 1; seed <= 20; ++seed) {
        UnsyncedRandom a(seed), b(seed);
        InterestingState sa, sb;
        CHECK(interesting_pick(sa, false, w, a) && interesting_pick(sb, false, bare, b));
        if (sa.hardpoint == 0) (void)b.range(0, 0);
        CHECK(a.range(0, 1000000) == b.range(0, 1000000));
    }
}

// #571 0x49d640 (hp != -1): the frame from Fire_Bone_A's world X axis d, turned by Rz(90); the eye's (0, 0, 200) sits
// at B + 200 (-sin(eps) cos(psi), -sin(eps) sin(psi), cos(eps)).
void test_hardpoint_frame() {
    const V3 b{10.0f, 20.0f, 30.0f};
    const V3 up{0.0f, 0.0f, 200.0f};
    CHECK(near(hardpoint_eye_frame(b, {1.0f, 0.0f, 0.0f}).apply(up), V3{10.0f, 20.0f, 230.0f}));
    const float c30 = std::cos(30.0f * kDegToRad), s30 = std::sin(30.0f * kDegToRad);
    CHECK(near(hardpoint_eye_frame(b, {c30, 0.0f, s30}).apply(up), b + V3{-100.0f, 0.0f, 200.0f * c30}));
    // Yaw 90 (d along +Y), raised 30: the offset tips back along -Y. Local +X maps to M (0, 1, 0) = (-1, 0, 0).
    const ObjectFrame f = hardpoint_eye_frame(b, {0.0f, 2.0f * c30, 2.0f * s30});  // the length does not matter
    CHECK(near(f.apply(up), b + V3{0.0f, -100.0f, 200.0f * c30}));
    CHECK(near(f.apply({1.0f, 0.0f, 0.0f}), b + V3{-1.0f, 0.0f, 0.0f}));
    CHECK(near(f.apply({0.0f, 1.0f, 0.0f}), b + V3{0.0f, -c30, -s30}));  // M (-1, 0, 0): minus the barrel
    // d straight up: yaw 0, pitch -90, so the eye goes along -X.
    CHECK(near(hardpoint_eye_frame(b, {0.0f, 0.0f, 1.0f}).apply(up), b + V3{-200.0f, 0.0f, 0.0f}));
    // The key resolves on the hardpoint anchor, without Ranged_Target_Z_Adjust.
    ShotKey k;
    k.attached = true;
    k.on_hardpoint = true;
    k.where = up;
    KeyAnchors an{frame_at({0.0f, 0.0f, 0.0f}), 6.0f, frame_at({0.0f, 0.0f, 0.0f}), 6.0f};
    an.hardpoint = hardpoint_eye_frame(b, {1.0f, 0.0f, 0.0f});
    CHECK(near(shot_key_position(k, an), V3{10.0f, 20.0f, 230.0f}));
}

InterestingObject hardpoint_object(int32_t hp = 1, uint32_t target = 77, bool shown = true) {
    InterestingObject o = object({10.0f, 4.0f, 6.0f});
    o.hardpoint = hp;
    o.hardpoint_target = target;
    o.hardpoint_target_shown = shown;
    return o;
}

// #571 0x4a47d0: the gates, the keys, the length and the zoom trigger; then the dispatcher step 3.
void test_hardpoint_shot() {
    int modes[3] = {0, 0, 0};
    for (uint64_t seed = 1; seed <= 60; ++seed) {
        UnsyncedRandom rng(seed);
        BattleCamShot s;
        CHECK(hardpoint_shot(hardpoint_object(), rng, s));
        CHECK(s.target == 42 && s.second == 77 && s.hardpoint == 1 && s.interesting && s.engine_loop);
        CHECK(s.eye.size() == 1 && s.eye[0].segment == ShotKey::Segment::Hold && s.eye[0].attached && s.eye[0].on_hardpoint &&
              near(s.eye[0].where, V3{0.0f, 0.0f, 200.0f}) && !s.eye[0].translate_only);
        CHECK(s.look.size() == 1 && s.look[0].segment == ShotKey::Segment::Hold && s.look[0].attached && s.look[0].on_second &&
              near(s.look[0].where, V3{}));
        const int32_t n = s.handheld_frames / 2;  // the noise runs 2n
        CHECK(s.handheld && s.handheld_frames == 2 * n && n >= 120 && n <= 180);
        CHECK(s.length == static_cast<int32_t>(static_cast<float>(kCinematicFps) *
                                               (static_cast<float>(n) / static_cast<float>(kCinematicFps))));
        CHECK(s.smoothing && near(*s.smoothing, 0.9f) && !s.look_filter);  // +0x1bd inherited
        CHECK(s.zoom.has_value());
        const ZoomTrigger z = s.zoom.value_or(ZoomTrigger{});
        CHECK(z.mode >= 0 && z.mode <= 2);
        ++modes[std::clamp(z.mode, 0, 2)];
        if (z.mode == 0) CHECK(z.target == 0 && z.earliest == 0);
        if (z.mode == 1) CHECK(z.target == 77 && z.earliest == n / 2);
        if (z.mode == 2) CHECK(z.target == 77 && z.earliest == n / 2 - 5);
    }
    CHECK(modes[0] > 0 && modes[1] > 0 && modes[2] > 0);
    // The gates fail before any draw: no hardpoint, no target, a hidden or faded target.
    for (const InterestingObject& o : {hardpoint_object(-1), hardpoint_object(1, 0), hardpoint_object(1, 77, false)}) {
        UnsyncedRandom a(9), b(9);
        BattleCamShot s;
        CHECK(!hardpoint_shot(o, a, s) && a.range(0, 1000000) == b.range(0, 1000000));
    }
    // The dispatcher: step 3 comes before the fighter chase (step 4); without a hardpoint the chase is taken.
    InterestingCategories c;
    InterestingObject f = hardpoint_object();
    f.category = c.fighter;
    UnsyncedRandom rng(4);
    BattleCamShot s;
    CHECK(interesting_shot(f, true, c, rng, s) && s.hardpoint == 1 && s.eye[0].on_hardpoint);
    f.hardpoint = -1;
    CHECK(interesting_shot(f, true, c, rng, s) && s.hardpoint == -1 && s.smoothing && near(*s.smoothing, 0.99f));
    f.hardpoint = 1;
    f.hardpoint_target_shown = false;  // the template fails: the dispatcher goes on
    CHECK(interesting_shot(f, true, c, rng, s) && s.hardpoint == -1);
}

// #571 0x49bdf0: the zoom trigger and the FOV keys. F0 = 55; the target's |E| = 10 at 100 units: fit = 2 atan(0.1).
void test_fov_zoom() {
    const float fit = 2.0f * std::atan(0.1f) / kDegToRad;  // 11.4: |55 - fit| > 10, T = clamp(fit, 25, 55) = 25
    CHECK(fit < 25.0f);
    ShotFov f;
    CHECK(near(f.step(5, 100, 55.0f, 10.0f, 100.0f), 55.0f) && f.keys().empty());  // nothing armed
    f.arm({1, 77, 60});
    CHECK(f.target() == 77);
    CHECK(near(f.step(60, 60, 55.0f, 10.0f, 100.0f), 55.0f) && f.keys().empty());         // not past the earliest frame
    CHECK(near(f.step(61, 35, 55.0f, 10.0f, 100.0f), 55.0f) && f.keys().empty());         // fewer than 36 frames left
    CHECK(near(f.step(61, 59, 55.0f, std::nullopt, 100.0f), 55.0f) && f.keys().empty());  // the target is gone
    CHECK(near(f.step(61, 59, 55.0f, 50.0f, 100.0f), 55.0f) && f.keys().empty());         // fit 53.1: within 10 degrees
    CHECK(f.target() == 77);  // kept armed: the zoom is re-tried each frame
    CHECK(near(f.step(61, 59, 55.0f, 10.0f, 100.0f), 55.0f));  // fires: keys (62, 55), (68, 25); F0 this frame
    CHECK(f.target() == 0 && f.keys().size() == 2);
    if (f.keys().size() == 2) {
        CHECK(f.keys()[0].frame == 62 && f.keys()[1].frame == 68 && near(f.keys()[0].degrees, 55.0f) &&
              near(f.keys()[1].degrees, 25.0f));
        CHECK(near(f.keys()[0].ease_out, 0.1f) && near(f.keys()[1].ease_in, 0.1f));
    }
    CHECK(near(f.step(61, 59, 55.0f, 10.0f, 100.0f), 55.0f));  // before the first key: F0
    CHECK(near(f.step(65, 56, 55.0f, 10.0f, 100.0f), 40.0f));  // half way, symmetric eases
    CHECK(near(f.step(68, 53, 55.0f, 10.0f, 100.0f), 25.0f) && near(f.step(200, 0, 55.0f, 10.0f, 100.0f), 25.0f));
    // z = 2: the slow two-step, mid = F0 + 0.75 (T - F0).
    ShotFov g;
    g.arm({2, 77, 55});
    CHECK(near(g.step(56, 64, 55.0f, 10.0f, 100.0f), 55.0f) && g.keys().size() == 4);
    if (g.keys().size() == 4)
        CHECK(g.keys()[1].frame == 63 && near(g.keys()[1].degrees, 32.5f) && g.keys()[2].frame == 78 &&
              near(g.keys()[2].degrees, 32.5f) && g.keys()[3].frame == 84 && near(g.keys()[3].degrees, 25.0f));
    CHECK(near(g.step(70, 50, 55.0f, 10.0f, 100.0f), 32.5f));
    // z = 0 disarms; the next shot's start clears the keys, not the trigger; End_Cinematic_Mode clears both.
    g.arm({0, 0, 0});
    CHECK(g.target() == 0 && g.keys().size() == 4);
    g.clear_keys();
    CHECK(g.keys().empty());
    g.arm({1, 77, 10});
    g.clear();
    CHECK(g.target() == 0 && near(g.step(50, 100, 55.0f, 10.0f, 100.0f), 55.0f));
    // In the controller: a hardpoint shot arms the trigger, the next shot keeps it armed, a stop clears it.
    World w;
    BattleCamGates gates;
    BattleCam cam;
    UnsyncedRandom rng(2);
    BattleCamShot hp;
    while (!hardpoint_shot(hardpoint_object(), rng, hp) || !hp.zoom || hp.zoom->mode != 1) hp = {};
    w.interesting = {hp, timed(5, 120)};
    CHECK(cam.movie_key_up(gates, w.picks()) && cam.shot().hardpoint == 1 && cam.fov().target() == 77);
    const int32_t e = hp.zoom ? hp.zoom->earliest : 0;
    CHECK(near(cam.shot_fov(e + 1, 55.0f, 10.0f, 100.0f), 55.0f) && cam.fov().keys().size() == 2);
    CHECK(near(cam.shot_fov(e + 8, 55.0f, 10.0f, 100.0f), 25.0f));  // fired at e + 1: keys at e + 2 and e + 8
    CHECK(cam.tick(hp.length, false, w.picks()) == 0 && cam.shot().target == 5 && cam.fov().keys().empty());
    CHECK(near(cam.shot_fov(10, 55.0f, 10.0f, 100.0f), 55.0f));
    cam.stop();
    CHECK(cam.fov().target() == 0);
}

// #572 a .tec writer for the fixtures: chunks (u32 id, u32 size | 0x80000000 for a container) and minis (u8 id, u8 size).
struct Tec {
    std::vector<uint8_t> b;
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
    void f32(float f) {
        uint32_t u = 0;
        std::memcpy(&u, &f, sizeof u);
        u32(u);
    }
};
std::vector<uint8_t> tec_chunk(uint32_t id, const std::vector<uint8_t>& body, bool container) {
    Tec t;
    t.u32(id);
    t.u32(static_cast<uint32_t>(body.size()) | (container ? 0x80000000u : 0u));
    t.b.insert(t.b.end(), body.begin(), body.end());
    return t.b;
}
std::vector<uint8_t> tec_mini_i(uint8_t id, int32_t v) {
    Tec t;
    t.b = {id, 4};
    t.u32(static_cast<uint32_t>(v));
    return t.b;
}
std::vector<uint8_t> tec_mini_f(uint8_t id, float v) {
    Tec t;
    t.b = {id, 4};
    t.f32(v);
    return t.b;
}
std::vector<uint8_t> tec_mini_v(uint8_t id, V3 v, uint8_t size = 12) {
    Tec t;
    t.b = {id, size};
    t.f32(v.x);
    t.f32(v.y);
    t.f32(v.z);
    t.b.resize(2u + size);
    return t.b;
}
std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts) {
    std::vector<uint8_t> out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}
// A key child (id 4) as the shipped files write it: frame, world, tangent, offset, mode, object, then eases.
std::vector<uint8_t> tec_key(int32_t frame, V3 offset, int32_t mode, float ease_out = 0.0f, uint8_t offset_size = 12) {
    return tec_chunk(4, cat({tec_mini_i(0x00, frame), tec_mini_v(0x01, {1000.0f, 2000.0f, 50.0f}), tec_mini_v(0x02, {1.0f, 2.0f, 3.0f}),
                             tec_mini_v(0x0a, offset, offset_size), tec_mini_i(0x03, mode), tec_mini_i(0x04, 1),
                             tec_mini_f(0x06, 0.5f), tec_mini_f(0x0b, ease_out), tec_mini_f(0x0c, 0.0f)}),
                     false);
}
std::vector<uint8_t> tec_fov(int32_t frame, int32_t mode, float deg) {
    return tec_chunk(5, cat({tec_mini_i(0x00, frame), tec_mini_i(0x03, mode), tec_mini_f(0x09, deg), tec_mini_f(0x0b, 0.0f),
                             tec_mini_f(0x0c, 0.0f)}),
                     false);
}
// The fixture: eye keys 0 / 120 (a third whose offset mini is short, dropped), look keys 0 / 90, FOV 55 -> 30 with a
// hold, a roll key, a shake with start / duration / frequency / amplitudes / eases, an empty chunk 8 and an unknown
// chunk 9 between them.
std::vector<uint8_t> tec_fixture() {
    return cat({tec_chunk(0, cat({tec_key(0, {100.0f, 0.0f, 50.0f}, 1, 0.5f), tec_key(120, {200.0f, 0.0f, 80.0f}, 2),
                                  tec_key(150, {1.0f, 1.0f, 1.0f}, 1, 0.0f, 4)}),
                          true),
                tec_chunk(9, {1, 2, 3, 4}, false),
                tec_chunk(1, cat({tec_key(0, {0.0f, 10.0f, 0.0f}, 1), tec_key(90, {0.0f, 0.0f, 0.0f}, 2)}), true),
                tec_chunk(2, cat({tec_fov(0, 2, 55.0f), tec_fov(60, 1, 55.0f), tec_fov(90, 1, 30.0f)}), true),
                tec_chunk(3, tec_fov(30, 1, -15.0f), true),
                tec_chunk(6, tec_chunk(7, cat({tec_mini_i(0x00, 20), tec_mini_i(0x0d, 60), tec_mini_f(0x0e, 100.0f), tec_mini_f(0x12, 10.0f),
                                               tec_mini_f(0x13, 5.0f), tec_mini_f(0x0c, 0.0f), tec_mini_f(0x0b, 0.5f)}),
                                          false),
                          true),
                tec_chunk(8, {}, false)});
}

// #572 0x4a7ce0 [H]: the fixture's lists, the failure cases.
void test_glory_parse() {
    GloryCinematic g;
    const std::vector<uint8_t> f = tec_fixture();
    CHECK(parse_glory_cinematic(f, g));
    CHECK(g.eye.size() == 2 && g.look.size() == 2 && g.fov.size() == 3 && g.roll.size() == 1 && g.shake.size() == 1);
    if (g.eye.size() == 2) {
        CHECK(g.eye[0].frame == 0 && g.eye[0].segment == ShotKey::Segment::Linear && near(g.eye[0].where, V3{100.0f, 0.0f, 50.0f}) &&
              near(g.eye[0].ease_out, 0.5f) && g.eye[0].period == 300);
        CHECK(g.eye[1].frame == 120 && g.eye[1].segment == ShotKey::Segment::Hold);
    }
    if (g.fov.size() == 3) CHECK(g.fov[0].hold && !g.fov[1].hold && near(g.fov[2].degrees, 30.0f) && g.fov[2].frame == 90);
    if (g.roll.size() == 1) CHECK(g.roll[0].frame == 30 && near(g.roll[0].degrees, -15.0f));
    if (g.shake.size() == 1) {
        const GloryShake& k = g.shake[0];
        CHECK(k.start == 20 && k.duration == 60 && near(k.frequency, 100.0f) && near(k.y_amplitude, 10.0f) && near(k.x_amplitude, 5.0f) &&
              near(k.ease_in, 0.0f) && near(k.ease_out, 0.5f));
        const ShakeEffect e = glory_shake_effect(k);  // Frequency = duration x v / 1000
        CHECK(near(e.frequency, 6.0f) && near(e.x_amplitude, 5.0f) && near(e.y_amplitude, 10.0f) && near(e.ease_out, 0.5f));
    }
    // Shake defaults: a child with only its start frame.
    GloryCinematic d;
    CHECK(parse_glory_cinematic(tec_chunk(6, tec_chunk(7, tec_mini_i(0x00, 5), false), true), d) && d.shake.size() == 1);
    if (d.shake.size() == 1)
        CHECK(d.shake[0].duration == 150 && near(d.shake[0].frequency, 1.0f) && near(d.shake[0].ease_in, 0.25f) &&
              near(d.shake[0].ease_out, 0.25f));
    // An empty known chunk still counts; only unknown chunks, or nothing, fail.
    CHECK(parse_glory_cinematic(tec_chunk(8, {}, false), d) && d.eye.empty());
    CHECK(!parse_glory_cinematic(tec_chunk(9, {1, 2}, false), d));
    CHECK(!parse_glory_cinematic(std::vector<uint8_t>{}, d));
    // A child of the wrong id ends its list: the key after it is not read.
    const std::vector<uint8_t> broken = tec_chunk(0, cat({tec_key(0, {}, 1), tec_fov(5, 1, 1.0f), tec_key(10, {}, 1)}), true);
    CHECK(parse_glory_cinematic(broken, d) && d.eye.size() == 1);
    // A truncated chunk ends the file.
    std::vector<uint8_t> cut = f;
    cut.resize(f.size() / 2);
    CHECK(parse_glory_cinematic(cut, d) && d.fov.empty());
}

// #572 0x4a3b40 [H]: the keys on the object (translate-only, turned once by R0), length, smoothing, look, clamp.
void test_glory_shot() {
    GloryCinematic g;
    CHECK(parse_glory_cinematic(tec_fixture(), g));
    InterestingObject o = object({10.0f, 4.0f, 6.0f});
    o.frame.axis[0] = {0.0f, 1.0f, 0.0f};  // facing +Y: R0 turns +X to +Y
    o.frame.axis[1] = {-1.0f, 0.0f, 0.0f};
    const BattleCamShot s = glory_shot(o, g);
    CHECK(s.target == 42 && s.interesting && s.eye.size() == 2 && s.look.size() == 2);
    if (s.eye.size() == 2) {
        CHECK(s.eye[0].attached && s.eye[0].translate_only && near(s.eye[0].where, V3{0.0f, 100.0f, 50.0f}));
        // The keys follow the object's position only: resolved at a moved, turned object they keep the start's turn.
        ObjectFrame moved = frame_at({500.0f, 0.0f, 0.0f});
        CHECK(near(shot_key_position(s.eye[0], moved, 0.0f), V3{500.0f, 100.0f, 50.0f}));
    }
    if (s.look.size() == 2) CHECK(near(s.look[0].where, V3{-10.0f, 0.0f, 0.0f}));
    CHECK(s.length == 120 && s.smoothing && near(*s.smoothing, 0.0f) && s.look_filter && !*s.look_filter && !s.handheld);
    CHECK(s.terrain_clamp && !*s.terrain_clamp && s.fov_keys.size() == 3 && s.roll_keys.size() == 1 && s.shakes.size() == 1);
    // Without a model R0 is the identity.
    InterestingObject bare = o;
    bare.model = false;
    const BattleCamShot b = glory_shot(bare, g);
    CHECK(!b.eye.empty() && near(b.eye[0].where, V3{100.0f, 0.0f, 50.0f}));
}

// #572 0x4a53f0 step 1: the pick is drawn before the open; a file that fails falls through to the other templates.
void test_glory_dispatch() {
    const std::vector<uint8_t> fixture = tec_fixture();
    std::vector<std::string> opened;
    const GloryLoader load = [&](std::string_view name, GloryCinematic& out) {
        opened.emplace_back(name);
        return name == "good.tec" && parse_glory_cinematic(fixture, out);
    };
    InterestingCategories c;
    InterestingObject o = object({10.0f, 4.0f, 6.0f});
    o.category = c.fighter;
    o.glory_files = {"good.tec"};
    UnsyncedRandom rng(3);
    BattleCamShot s;
    CHECK(interesting_shot(o, true, c, rng, s, load) && s.length == 120 && s.fov_keys.size() == 3 && opened.size() == 1);
    // A file that does not load: the fighter chase (step 4), after one more draw than a type without files.
    o.glory_files = {"bad.tec"};
    UnsyncedRandom a(8), b(8);
    BattleCamShot sa, sb;
    CHECK(interesting_shot(o, true, c, a, sa, load) && sa.smoothing && near(*sa.smoothing, 0.99f) && opened.back() == "bad.tec");
    InterestingObject none = o;
    none.glory_files.clear();
    (void)b.range(0, 0);  // the pick of a one-file list
    CHECK(interesting_shot(none, true, c, b, sb, load) && a.range(0, 1000000) == b.range(0, 1000000));
    // Two files: either is opened.
    o.glory_files = {"bad.tec", "good.tec"};
    bool good = false, bad = false;
    for (uint64_t seed = 1; seed <= 20; ++seed) {
        UnsyncedRandom r(seed);
        BattleCamShot t;
        CHECK(interesting_shot(o, true, c, r, t, load));
        (t.fov_keys.empty() ? bad : good) = true;
    }
    CHECK(good && bad);
    // No loader: the files are never opened, the draw is still made.
    const size_t before = opened.size();
    CHECK(interesting_shot(o, true, c, rng, s) && opened.size() == before);
}

// #572 in the controller: the FOV and roll keys, the cleared terrain clamp, and the death path's stop-then-start.
void test_glory_controller() {
    GloryCinematic g;
    CHECK(parse_glory_cinematic(tec_fixture(), g));
    const BattleCamShot glory = glory_shot(object({10.0f, 4.0f, 6.0f}), g);
    World w;
    BattleCamGates gates;
    BattleCam cam;
    w.interesting = {timed(1, 300), glory, timed(3, 300)};
    CHECK(cam.movie_key_up(gates, w.picks()) && cam.terrain_clamp() && cam.shot().target == 1);
    CHECK(cam.tick(300, false, w.picks()) == 0 && cam.shot().target == 42 && !cam.terrain_clamp());  // the glory shot
    CHECK(near(cam.shot_fov(10, 60.0f, std::nullopt, 100.0f), 55.0f));   // key 0 holds (mode 2) to frame 60
    const float before_zoom = cam.shot_fov(74, 60.0f, std::nullopt, 100.0f);
    CHECK(near(cam.shot_fov(75, 60.0f, std::nullopt, 100.0f, 0.5f), (before_zoom + 42.5f) * 0.5f));
    CHECK(near(cam.shot_fov(75, 60.0f, std::nullopt, 100.0f), 42.5f));   // 55 -> 30 between 60 and 90
    CHECK(near(cam.shot_fov(200, 60.0f, std::nullopt, 100.0f), 30.0f));
    CHECK(near(cam.shot_roll(0), 0.0f) && near(cam.shot_roll(30), -15.0f) && near(cam.shot_roll(100), -15.0f));
    CHECK(near(cam.smooth_eye({0.0f, 0.0f, 0.0f}, 0), {0.0f, 0.0f, 0.0f}) && near(cam.smooth_eye({90.0f, 0.0f, 0.0f}, 1), {90.0f, 0.0f, 0.0f}));
    CHECK(!cam.look_filter());
    // The next interesting shot sets the clamp again and has no FOV keys.
    CHECK(cam.tick(120, false, w.picks()) == 0 && cam.shot().target == 3 && cam.terrain_clamp() && cam.fov().keys().empty());
    // The death path: the running shot stops; with a loaded file the glory shot runs in state 3, without one the cam is off.
    cam.death_glory(glory);
    CHECK(cam.state() == State::Movie && cam.shot().target == 42 && cam.fov().keys().size() == 3);
    cam.death_glory(std::nullopt);
    CHECK(!cam.active() && !cam.terrain_clamp());  // +0x315 = 0 even when the file fails
}

// #572 on the installed game (ALAMO_FOC_DATA): every shipped death clone's Glory_Cinematics file loads through the VFS
// (base EaW's cinematics.meg) and parses; CAM_SDestroyer_Glory01's lists as the RE read them.
void test_glory_shipped() {
    // ledger: verifies GameObjectType.Glory_Cinematics
    std::string err;
    const alamo::game::GameData* data_ptr = alamo::test::shared_foc_data(&err);
    if (!data_ptr) {
        if (err.empty()) {
            std::printf("alamo_game_battle_cam_tests: ALAMO_FOC_DATA not set: the shipped glory files are skipped\n");
            return;
        }
        std::printf("FAIL load_game_data: %s\n", err.c_str());
        ++g_fail;
        return;
    }
    if (!data_ptr->files) {
        std::printf("FAIL load_game_data: no FileProvider\n");
        ++g_fail;
        return;
    }
    const alamo::game::GameData& data = *data_ptr;
    size_t files = 0;
    for (const char* name : {"Star_Destroyer_Death_Clone", "Arc_Hammer_Death_Clone", "Calamari_Cruiser_Death_Clone",
                             "Home_One_Death_Clone", "AT_AT_Walker_Death_Clone_00"}) {
        const alamo::objects::TypeIndex t = data.types.resolve_name(name);
        CHECK(t != alamo::objects::kNone);
        if (t == alamo::objects::kNone) continue;
        const std::vector<std::string> names = glory_file_names(data.types.get_list(t, "Glory_Cinematics"));
        CHECK(!names.empty());
        for (const std::string& n : names) {
            std::vector<uint8_t> bytes;
            GloryCinematic g;
            const bool read = data.files->read(glory_file_path(n), bytes);
            CHECK(read && parse_glory_cinematic(bytes, g) && !g.eye.empty() && !g.look.empty() && !g.fov.empty());
            // The keys go in in file order, so the files must be frame-sorted.
            for (const auto* keys : {&g.eye, &g.look})
                for (size_t i = 1; i < keys->size(); ++i) CHECK((*keys)[i - 1].frame < (*keys)[i].frame);
            for (const auto* keys : {&g.fov, &g.roll})
                for (size_t i = 1; i < keys->size(); ++i) CHECK((*keys)[i - 1].frame < (*keys)[i].frame);
            if (!read) std::printf("  not read: %s\n", n.c_str());
            ++files;
        }
    }
    CHECK(files == 7);  // the AT-AT clone lists three files in one entry
    std::vector<uint8_t> bytes;
    GloryCinematic sd;
    CHECK(data.files->read(glory_file_path("CAM_SDestroyer_Glory01.tec"), bytes) && parse_glory_cinematic(bytes, sd));
    CHECK(sd.eye.size() == 10 && sd.look.size() == 6 && sd.fov.size() == 1 && sd.roll.size() == 2 && sd.shake.empty());
    if (!sd.eye.empty()) CHECK(sd.eye[0].frame == 0 && near(sd.eye[0].where, V3{635.689f, -862.355f, 379.0f}));
    if (sd.roll.size() == 2) CHECK(sd.roll[1].frame == 1800 && near(sd.roll[1].degrees, -15.0f));
    std::printf("glory files: %zu shipped files parsed\n", files);
}

// #563 0x49f370: the bombing-run shot's keys and length, and its place after the clash in the picks and the chain.
void test_bombing_run() {
    BombingRunView v;
    v.bomber = 40;
    v.target = 41;
    v.bomber_at = {0.0f, 0.0f, 100.0f};
    v.target_at = {1000.0f, 0.0f, 100.0f};
    v.speed = 10.0f;
    v.range = 200.0f;
    BattleCamShot s;
    UnsyncedRandom rng{7}, ref{7};
    CHECK(bombing_run_shot(v, rng, s));
    (void)ref.range(0, 1);  // one rand(0, 1) per built shot
    CHECK(rng.range(0, 1000) == ref.range(0, 1000));
    CHECK(!s.engine_loop);  // +0x318 stays
    // n = (1000 - 200) / 10 = 80: chase keys at 0 and 50 on the bomber, the orbit of the marker at 80.
    CHECK(s.target == 40 && s.second == 41 && s.bombing_run && s.smoothing && *s.smoothing == 0.0f && !s.handheld && !s.interesting);
    CHECK(s.eye.size() == 3 && s.look.size() == 1);
    if (s.eye.size() == 3 && s.look.size() == 1) {
        for (size_t i = 0; i < 2; ++i)
            CHECK(s.eye[i].segment == ShotKey::Segment::Linear && s.eye[i].attached && !s.eye[i].on_second &&
                  near(s.eye[i].where, {15.0f, 60.0f, 30.0f}));
        CHECK(s.eye[0].frame == 0 && s.eye[1].frame == 50);
        const ShotKey& o = s.eye[2];
        CHECK(o.frame == 80 && o.segment == ShotKey::Segment::Orbit && o.attached && o.on_second && o.period == 600 && o.reverse &&
              near(o.where, {300.0f, 300.0f, 250.0f}));
        const ShotKey& l = s.look[0];
        CHECK(l.frame == 50 && l.segment == ShotKey::Segment::Linear && !l.attached && near(l.where, {1000.0f, 0.0f, 100.0f}));
    }
    // Length: FPS x (600 / FPS + (int)(dist / speed)) = 30 x (20 + 100) (retail's seconds / frames mix-up, kept).
    CHECK(s.length == 3600);
    // A bomber already in range: n = -10, the keys stay in frame order (0x499c60 inserts by frame).
    v.target_at = {100.0f, 0.0f, 100.0f};
    CHECK(bombing_run_shot(v, rng, s) && s.eye.size() == 3 && s.eye[0].frame == -40 && s.eye[1].frame == -10 &&
          s.eye[1].segment == ShotKey::Segment::Orbit && s.eye[2].frame == 0);
    v.speed = 0.0f;  // [port] no speed: no shot
    CHECK(!bombing_run_shot(v, rng, s));
    v.speed = 10.0f;
    v.target_at = {1000.0f, 0.0f, 100.0f};

    // Movie Mode: with no clash the run comes before the interesting object; a clash comes first.
    World w;
    BattleCamGates g;
    BattleCam cam;
    w.run = v;
    w.interesting = {timed(1, 60)};
    CHECK(cam.movie_key_up(g, w.picks()) && cam.state() == State::Movie && cam.shot().bombing_run && cam.shot().target == 40);
    CHECK(w.interesting_first.empty());
    cam.stop();
    w.clashes = {1};
    CHECK(cam.movie_key_up(g, w.picks()) && cam.shot().clash == 1);
    // The clash ends: the chain takes the run.
    w.clashes.clear();
    cam.clash_ended(w.picks());
    CHECK(cam.active() && cam.shot().bombing_run);
    // The run ends (+0x32c): the chain, here nothing (the run is over and no interesting object was reached), so stop.
    w.run.reset();
    cam.bombing_run_ended(w.picks());
    CHECK(!cam.active());
    // A shot that is not the run's ignores the call.
    w.clashes = {1};
    CHECK(cam.movie_key_up(g, w.picks()) && cam.shot().clash == 1);
    cam.bombing_run_ended(w.picks());
    CHECK(cam.active() && cam.shot().clash == 1);
    // A run shot whose length expired while the key was held: the expiry cleared +0x32c, so the run's end does nothing.
    cam.stop();
    w.clashes.clear();
    w.run = v;
    CHECK(cam.movie_key_up(g, w.picks()) && cam.shot().bombing_run);
    CHECK(cam.key_down(Key::MovieMode, g, w.picks()));
    const int32_t len = cam.shot().length;
    (void)cam.tick(len, false, w.picks());  // expired, frozen: the hold keeps the shot
    CHECK(cam.active() && !cam.shot().bombing_run);
    w.run.reset();
    cam.bombing_run_ended(w.picks());
    CHECK(cam.active() && !cam.shot().bombing_run);
}

void test_toggle_and_smoothing() {
    World w;
    BattleCamGates g;
    BattleCam cam;
    cam.toggle(g, w.picks());  // no clash: nothing
    CHECK(!cam.active());
    w.clashes = {3};
    cam.toggle(g, w.picks());
    CHECK(cam.state() == State::Movie && cam.shot().clash == 3);
    cam.toggle(g, w.picks());  // a running cam stops (never cycles)
    CHECK(!cam.active());
    // b_camera_t skips the key-up gates.
    BattleCamGates locked = g;
    locked.controls_locked = true;
    locked.combat_cinematic = false;
    cam.toggle(locked, w.picks());
    CHECK(cam.active());
    cam.stop();
    // Smoothing 0.9 per shot frame: clock 0 is the keyed eye, then 10 % of the way per frame.
    CHECK(cam.key_down(Key::CinematicView, g, w.picks()));
    CHECK(near(cam.smooth_eye({0.0f, 0.0f, 0.0f}, 0), {0.0f, 0.0f, 0.0f}));
    CHECK(near(cam.smooth_eye({100.0f, 0.0f, 0.0f}, 1), {10.0f, 0.0f, 0.0f}));
    CHECK(near(cam.smooth_eye({100.0f, 0.0f, 0.0f}, 1), {10.0f, 0.0f, 0.0f}));  // the same clock: unchanged
    const V3 halfway = cam.smooth_eye({100.0f, 0.0f, 0.0f}, 1.5f);
    CHECK(halfway.x > 10.0f && halfway.x < 19.0f);
    CHECK(near(cam.smooth_eye({100.0f, 0.0f, 0.0f}, 1.5f), halfway));
    CHECK(near(cam.smooth_eye({100.0f, 0.0f, 0.0f}, 3), {27.1f, 0.0f, 0.0f}));  // two frames: 1 - 0.9^2 of the rest
    // The hero clash shot has no smoothing.
    cam.stop();
    cam.toggle(g, w.picks());
    CHECK(near(cam.smooth_eye({0.0f, 0.0f, 0.0f}, 0), {0.0f, 0.0f, 0.0f}));
    CHECK(near(cam.smooth_eye({100.0f, 0.0f, 0.0f}, 1), {100.0f, 0.0f, 0.0f}));
}

// #671: the formula written out with plain arrays (index 0 = newest), as docs/re/BATTLE_CAM.md "The look filter" gives it.
struct RefFilter {
    static constexpr int N = kCinematicFps + 1, A = 15, L = 21;  // (int)(30 x 0.5), (int)(30 x 0.7)
    V3 h[N], s[N], v[N], acc[N];
    float w[N], c[N];
    int last = 0;
    V3 out;
    explicit RefFilter(V3 p) {
        for (int i = 0; i < N; ++i) {
            h[i] = s[i] = p;
            v[i] = acc[i] = V3{};
            w[i] = static_cast<float>(i) / static_cast<float>(N) + 1.0f;
            c[i] = i == 0 ? w[i] : c[i - 1] + w[i];
        }
        out = p;
    }
    V3 step(int frame, V3 look) {
        if (frame <= last) return out;
        last = frame;
        V3 avg = look;
        for (int i = 0; i < A - 1; ++i) avg = avg + h[i];
        avg = avg * (1.0f / static_cast<float>(A));
        for (int i = N - 1; i > 0; --i) {
            h[i] = h[i - 1];
            s[i] = s[i - 1];
            v[i] = v[i - 1];
            acc[i] = acc[i - 1];
        }
        h[0] = look;
        s[0] = avg;
        v[0] = s[0] - s[1];
        acc[0] = v[0] - v[1];
        V3 sv{}, sa{};
        for (int i = 0; i < L; ++i) {
            sv = sv + v[i] * w[i];
            sa = sa + acc[i] * w[i];
        }
        out = s[L] + sv * ((0.25f + 0.7f) * 30.0f / c[L - 1]) + sa * (1.0f / c[L - 1]);
        return out;
    }
};

void test_look_filter() {
    // Unseeded: the input.
    LookFilter f;
    CHECK(near(f.step(5, {1.0f, 2.0f, 3.0f}, false), V3{1.0f, 2.0f, 3.0f}));
    // A still look stays put.
    f.seed({10.0f, 20.0f, 30.0f});
    for (int t = 0; t < 50; ++t) CHECK(near(f.step(t, {10.0f, 20.0f, 30.0f}, false), V3{10.0f, 20.0f, 30.0f}));
    // A look path (a ramp, then a turn) against the reference; frame 0 and a repeated frame update nothing.
    const V3 p0{100.0f, -50.0f, 20.0f};
    LookFilter g;
    g.seed(p0);
    RefFilter r(p0);
    CHECK(near(g.step(0, {500.0f, 0.0f, 0.0f}, false), p0));  // frame <= +0x1c0 (0): the seed
    const auto path = [](int t) {
        const float f = static_cast<float>(t);
        return t < 60 ? V3{100.0f + 4.0f * f, -50.0f, 20.0f} : V3{340.0f, -50.0f + 3.0f * (f - 60.0f), 20.0f + 0.5f * (f - 60.0f)};
    };
    bool ok = true;
    for (int t = 1; t <= 120; ++t) {
        const V3 want = r.step(t, path(t));
        ok = ok && near(g.step(t, path(t), false), want, 0.05f);
        if (t == 7) ok = ok && near(g.step(7, {0.0f, 0.0f, 0.0f}, false), want, 0.05f);  // the same frame again: held
        if (t == 55) ok = ok && near(want, path(55) + V3{2.0f, 0.0f, 0.0f}, 0.5f);  // a settled ramp leads by v / 2
    }
    CHECK(ok);
    // `raw` returns the input and still updates the state.
    LookFilter a, b;
    a.seed(p0);
    b.seed(p0);
    for (int t = 1; t <= 30; ++t) {
        CHECK(near(a.step(t, path(t), true), path(t)));
        (void)b.step(t, path(t), false);
    }
    CHECK(near(a.step(31, path(31), false), b.step(31, path(31), false)));

    // +0x1bd per template (Global.c's writers): 1 for the attack run, push-in, land flying shot and fly-past; 0 for the
    // fighter chase and the bombing run; the others leave it unset.
    UnsyncedRandom rng(11);
    BattleCamShot s;
    CHECK(attack_run_shot(with_target(), rng, s) && s.look_filter && *s.look_filter);
    s = fighter_chase_shot(object({10.0f, 4.0f, 6.0f}), rng);
    CHECK(s.look_filter && !*s.look_filter);
    CHECK(push_in_shot(ground({2.0f, 2.0f, 4.0f}), rng, s) && s.look_filter && *s.look_filter);
    CHECK(land_flying_shot(ground({6.0f, 6.0f, 3.0f}, true, true), rng, s) && s.look_filter && *s.look_filter);
    bool fly = false;
    for (int i = 0; i < 20 && !fly; ++i) fly = fly_past_shot(object({40.0f, 80.0f, 20.0f}), true, rng, s);
    CHECK(fly && s.look_filter && *s.look_filter);
    CHECK(!orbit_shot(object({10.0f, 4.0f, 6.0f}), rng).look_filter && !static_shot(object({10.0f, 4.0f, 6.0f}), false, rng).look_filter);
    BombingRunView v;
    v.bomber = 1;
    v.target = 2;
    v.target_at = {1000.0f, 0.0f, 0.0f};
    v.speed = 10.0f;
    CHECK(bombing_run_shot(v, rng, s) && s.look_filter && !*s.look_filter);

    // The cam keeps +0x1bd across a chained shot that does not write it; stopping clears it.
    World w;
    BattleCamGates gates;
    BattleCam cam;
    BattleCamShot on = timed(1, 30), inherit = timed(2, 30);
    on.look_filter = true;
    w.interesting = {on, inherit};
    CHECK(cam.movie_key_up(gates, w.picks()) && cam.shot().target == 1 && cam.look_filter());
    // Frame 0 seeds the filter with the shot's first look; it follows the filter while +0x1bd is set.
    CHECK(near(cam.filter_look(p0, 0), p0));
    CHECK(!near(cam.filter_look(p0 + V3{300.0f, 0.0f, 0.0f}, 1), p0 + V3{300.0f, 0.0f, 0.0f}));
    CHECK(cam.tick(30, false, w.picks()) == 0 && cam.shot().target == 2 && cam.look_filter());  // inherited
    cam.stop();
    CHECK(!cam.look_filter() && near(cam.filter_look({5.0f, 5.0f, 5.0f}, 3), V3{5.0f, 5.0f, 5.0f}));  // the raw look
}

void test_space_focus_latch() {
    // Tactical 360: Ctrl + Space must never launch MovieMode on Space key-up even if Ctrl is released before Space;
    // releasing Space before Ctrl must also clear the latch so the next unmodified Space tap still launches MovieMode.
    World w;
    BattleCamGates gates;
    BattleCam cam;
    w.interesting = {timed(1, 30), timed(2, 30)};
    SpaceFocusLatch latch;

    // 1. Ctrl + Space pressed, Ctrl released first, then Space released -> swallowed, MovieMode stays inactive
    CHECK(latch.on_press(true, cam.active(), true, false, false, true));
    if (!latch.swallow_key_up()) (void)cam.movie_key_up(gates, w.picks());
    CHECK(!cam.active());

    // 2. Subsequent unmodified Space tap launches MovieMode cleanly
    CHECK(!latch.on_press(true, cam.active(), false, false, false, true));
    if (!latch.swallow_key_up()) (void)cam.movie_key_up(gates, w.picks());
    CHECK(cam.active());
    cam.stop();

    // 3. Ctrl + Space pressed, Space released while Ctrl still held -> latch clears cleanly, next plain Space works
    CHECK(latch.on_press(true, cam.active(), true, false, false, true));
    CHECK(latch.swallow_key_up());
    CHECK(!latch.swallow_key_up());
    if (!latch.swallow_key_up()) (void)cam.movie_key_up(gates, w.picks());
    CHECK(cam.active());
    cam.stop();

    // 4. Current Controls (tactical360 = false): latch never intercepts Ctrl + Space
    CHECK(!latch.on_press(false, cam.active(), true, false, false, true));
    CHECK(!latch.swallow_key_up());

    // 5. #1544: rebound Focus Selection latches only the rebound VK and never swallows Space key-up.
    CHECK(latch.on_focus_press(true, cam.active(), 'F'));
    CHECK(!latch.swallow_key_up(0x20));  // Space is NOT swallowed
    CHECK(latch.swallow_key_up('F'));    // 'F' IS swallowed once
    CHECK(!latch.swallow_key_up('F'));
}

void test_space_hull_clearance() {
    // #1606: Orinda, looking past Reaper. Lusankya's nearest corner crossed 10,000
    // between frames 1080 and 1081, with the far corner still over 15,850 away.
    const float far_clip = battle_cam_far_clip(true, 600000000.0f);
    CHECK(far_clip > 15861.3f);
    CHECK(battle_cam_far_clip(true, 7000.0f) == 10000.0f);
    CHECK(battle_cam_far_clip(false, 7000.0f) == 10000.0f);
    // #1543: a huge In_Background skydome / aurora (such as Space_Aurora_Brown_02 at origin with r ~ 81k) must never
    // eject the space BattleCam eye outside the skybox; non-combat props, hidden/dying/contained objects, and zero
    // bounds must also be ignored, while a live drawn combat ship still pushes the eye clear (#1466).
    const V3 eye{-2947.5f, -4146.0f, 250.0f};
    const std::vector<HullClearanceObject> scenery = {
        // Skydome / aurora backdrop containing the entire battle
        {.position = {0.0f, 0.0f, 0.0f}, .half_extents = {81191.7f, 81191.7f, 81191.7f}, .drawable = true, .background = true, .hidden_or_inactive = false, .combat_unit = false},
        // Non-combat asteroid / nebula prop overlapping the camera
        {.position = eye, .half_extents = {500.0f, 500.0f, 500.0f}, .drawable = true, .background = false, .hidden_or_inactive = false, .combat_unit = false},
        // Non-drawable combat marker overlapping the camera
        {.position = eye, .half_extents = {200.0f, 200.0f, 200.0f}, .drawable = false, .background = false, .hidden_or_inactive = false, .combat_unit = true},
        // Fog-hidden / dying / corpse / contained combat unit overlapping the camera
        {.position = eye, .half_extents = {200.0f, 200.0f, 200.0f}, .drawable = true, .background = false, .hidden_or_inactive = true, .combat_unit = true},
        // Combat unit with missing model bounds (0)
        {.position = eye, .half_extents = {0.0f, 0.0f, 0.0f}, .drawable = true, .background = false, .hidden_or_inactive = false, .combat_unit = true},
    };
    CHECK(near(clear_space_battle_cam_eye(eye, scenery), eye));

    // Live drawn combat ship: eye inside its hull sphere is pushed radially to max_he + 16.
    const std::vector<HullClearanceObject> with_ship = {
        scenery[0],
        {.position = {100.0f, 200.0f, 0.0f}, .half_extents = {120.0f, 40.0f, 30.0f}, .drawable = true, .background = false, .hidden_or_inactive = false, .combat_unit = true},
    };
    const V3 pushed = clear_space_battle_cam_eye({150.0f, 200.0f, 0.0f}, with_ship);
    CHECK(near(pushed, {100.0f + 136.0f, 200.0f, 0.0f}));

    // #1606: pushing out of the second hull must not put the camera back inside the first.
    auto overlap = with_ship;
    overlap.push_back(with_ship.back());
    overlap.back().position.x += 200.0f;
    const V3 below = clear_space_battle_cam_eye({150.0f, 200.0f, -0.01f}, overlap);
    const V3 above = clear_space_battle_cam_eye({150.0f, 200.0f, 0.01f}, overlap, 16.0f, below.z);
    CHECK(below.z < 0.0f && near(below, above, 1.0f));
    // TR Orinda: the camera is above both hulls, but still below world zero.
    auto fleet = overlap;
    for (auto& ship : fleet) ship.position.z -= 690.0f;
    const V3 high = clear_space_battle_cam_eye({150.0f, 200.0f, 0.01f}, overlap);
    const V3 shifted = clear_space_battle_cam_eye({150.0f, 200.0f, -690.01f}, fleet, 16.0f, high.z - 690.0f);
    CHECK(near(shifted, high - V3{0, 0, 690}, 1.0f));
    // A hull crossing the camera needs the final projection even between
    // ticks. Keep the view outside the ship and follow it without a snap.
    FlybyPath crossing;
    V3 last{};
    for (int tick = 0; tick <= 10; ++tick) {
        auto ship = with_ship.back();
        ship.position = {160.0f - 10.0f * static_cast<float>(tick), 0, 0};
        const std::span hull(&ship, 1);
        const V3 push = clear_space_battle_cam_eye({}, hull);
        for (float alpha : {0.0f, 0.5f, 1.0f}) {
            const auto pose = crossing.sample(tick, alpha, {}, {0, 100, 0}, push);
            ship.position.x = 160.0f - 10.0f * (static_cast<float>(tick) - 1.0f + alpha);
            const V3 drawn = clear_space_battle_cam_eye(pose.eye, hull);
            CHECK(ship.position.x - drawn.x >= 136.0f);
            CHECK(drawn.x <= last.x && last.x - drawn.x <= 5.01f);
            last = drawn;
        }
    }
    for (int order = 0; order < 2; ++order) {
        for (float z : {-10.0f, 0.0f, 10.0f}) {
            const V3 clear = clear_space_battle_cam_eye({150.0f, 200.0f, z}, overlap);
            for (size_t i = 1; i < overlap.size(); ++i) {
                const V3 d = clear - overlap[i].position;
                CHECK(alamo::tactical::dot(d, d) >= 136.0f * 136.0f);
            }
            CHECK(near(clear_space_battle_cam_eye(clear, overlap), clear));
        }
        std::swap(overlap[1], overlap[2]);
    }
}

#ifdef ALAMO_GAME_HAVE_CONTROLS
void test_wing_hotkey_matching() {
    using namespace alamo::ui;
    auto press = [](uint32_t key, bool shift = false, bool ctrl = false, bool alt = false) {
        InputState in;
        InputFrame f;
        f.keys_down.set(key);
        f.keys_pressed.set(key);
        if (shift) f.keys_down.set(vk::kShift);
        if (ctrl) f.keys_down.set(vk::kControl);
        if (alt) f.keys_down.set(vk::kAlt);
        in.update(f);
        return in;
    };

    // 1. Default F2 / F3 trigger fighter / bomber wing with Shift-add and Ctrl-centre
    HotkeyTable ht;
    {
        const auto m = match_wing_hotkey(press(0x71), ht);
        CHECK(m && m->wing == 0 && !m->add && !m->centre_only);
    }
    {
        const auto m = match_wing_hotkey(press(0x71, true, false), ht);
        CHECK(m && m->wing == 0 && m->add && !m->centre_only);
    }
    {
        const auto m = match_wing_hotkey(press(0x72, false, true), ht);
        CHECK(m && m->wing == 1 && !m->add && m->centre_only);
    }

    // 2. Rebind Fighter Wing to F4 (0x73): F4 triggers it, F2 stops triggering it!
    ht.bind(hk::kSelectFighterWing, {0x73, HotkeyMod::None});
    CHECK(!match_wing_hotkey(press(0x71), ht).has_value());
    {
        const auto m = match_wing_hotkey(press(0x73), ht);
        CHECK(m && m->wing == 0 && !m->add && !m->centre_only);
    }

    // 3. Rebind Fighter Wing to 'G' (unmodified): 'G' triggers wing, but Ctrl+G (RocketAttack) does NOT shadow the ability.
    ht.bind(hk::kSelectFighterWing, {'G', HotkeyMod::None});
    CHECK(match_wing_hotkey(press('G'), ht).has_value());
    CHECK(!match_wing_hotkey(press('G', false, true), ht).has_value());  // Ctrl+G is Ability_RocketAttack

    // 4. Unbound wing slot never fires.
    ht.bind(hk::kSelectBomberWing, HotkeyBinding{});
    CHECK(!match_wing_hotkey(press(0x72), ht).has_value());
}
#endif

}  // namespace

ALAMO_TEST_MAIN("alamo_game_battle_cam_tests") {
    if (alamo::test::run_synthetic_part()) {
        test_orbit();
        test_views();
        test_movie_mode();
        test_mouse();
        test_space_entry();
        test_cinematic_view();
        test_polish();
        test_saliency_rank();
        test_interesting_pick();
        test_interesting_templates();
        test_ground_templates();
        test_ground_dispatch();
        test_second_anchor();
        test_structure_shot();
        test_attack_run();
        test_fighter_chase();
        test_follow_dispatch();
        test_menu_flyby();
        test_flyby_turn();
        test_flyby_subject_loss();
        test_flyby_vertical();
        test_interesting_chain();
        test_toggle_and_smoothing();
        test_bombing_run();
        test_look_filter();
        test_hardpoint_pick();
        test_hardpoint_frame();
        test_hardpoint_shot();
        test_fov_zoom();
        test_glory_parse();
        test_glory_shot();
        test_glory_dispatch();
        test_glory_controller();
        test_space_focus_latch();
        test_space_hull_clearance();
#ifdef ALAMO_GAME_HAVE_CONTROLS
        test_wing_hotkey_matching();
#endif
        CHECK((glory_file_names(std::vector<std::string_view>{"a.tec, b.tec ,c.tec", "", " d.tec"}) ==
               std::vector<std::string>{"a.tec", "b.tec", "c.tec", "d.tec"}));
    }
    if (alamo::test::run_retail_part()) {
        test_glory_shipped();
    }
    std::printf(g_fail == 0 ? "game battle cam tests passed\n" : "%d game battle cam check(s) FAILED\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
