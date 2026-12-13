// the story script's cinematic camera, fade and letterbox models (story_camera.hpp), data-free.
#include <cmath>
#include <cstdio>

#include "alamo/core/bytes.hpp"
#include "alamo/game/story_camera.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/game/story_overlay.hpp"
#endif
#include "alamo/test/support.hpp"

using namespace alamo::game;
using alamo::tactical::Vec3;

namespace {

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }
bool near(const Vec3& a, const Vec3& b, float eps = 1e-3f) { return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps); }

#ifdef ALAMO_SIM_HAVE_STORY
void overlay_test() {
    using Screen = StoryPlayback::Screen;
    using Op = alamo::lua::PresentationOp;
    StoryOverlay overlay;
    StoryPresenter presenter;
    StoryPlayback playback;
    BattleTransition transition;
    std::string order;
    StoryCameraPort camera;
    camera.release = [&] { order += 'R'; };
    camera.pose = [&] {
        CHECK(overlay.hides_hud());
        order += 'P';
        return ScriptPose{{1, 2, 3}, {4, 5, 6}};
    };
    StoryOverlay::Scene scene;
    scene.tactical = true;
    scene.camera = camera;
    scene.fog_hidden = [&](bool hidden) { CHECK(hidden); order += 'F'; };
    StoryOverlay::Frame frame;
    frame.simulation = [&] { order += 'S'; };
    frame.presentation = [&] {
        StoryOverlay::Events events;
        events.cinematic = [&](const auto&) { order += 'C'; };
        events.message = [&](const auto&) { order += 'M'; };
        uint32_t seq = 1;
        for (Op op : {Op::GameMessage, Op::FadeScreenOut, Op::LetterBoxIn, Op::StartCinematicCamera}) {
            alamo::lua::PresentationEvent e;
            e.seq = seq++;
            e.op = op;
            overlay.dispatch(playback, e, scene, events);
            overlay.dispatch(playback, e, scene, events);
        }
    };
    frame.linked = [&] { order += 'L'; return StoryOverlay::Link{}; };
    frame.rewards = [&] { order += 'W'; };
    frame.scene = [&] { return scene; };
    frame.movies = [&] { order += 'B'; };
    frame.notifications = [&] { order += 'N'; };
    overlay.step({10.0, false, Screen::Battle, 1, &playback}, playback, presenter, transition, frame);
    CHECK(order == "SCMCCCRPLWFBN");
    CHECK(overlay.camera().active());
    frame.presentation = {};
    overlay.step({10.25, false, Screen::Battle, 1, &playback}, playback, presenter, transition, frame);
    CHECK(near(overlay.alpha(10.25), 0.5f) && near(overlay.bars(), 0.5f));

    // Existing game chunk v5, fade then letterbox. Starts are relative to their respective clocks.
    alamo::ByteWriter legacy, written;
    legacy.u8(1).f64(-0.25).f64(0.5).f32(0).f32(1).f64(-0.25).f64(0.5).boolean(true);
    overlay.write(written, 10.25);
    CHECK(written.bytes() == legacy.bytes());
    StoryOverlay loaded;
    StoryPlayback fresh;
    loaded.load(legacy.bytes(), Screen::Battle);
    loaded.step({50.0, false, Screen::BattleLoad, 0, &fresh}, fresh, presenter, transition, {});
    CHECK(loaded.alpha(50.0) == 0.0f);
    loaded.step({51.0, false, Screen::Battle, 1, &fresh}, fresh, presenter, transition, {});
    CHECK(near(loaded.alpha(51.0), 0.5f) && near(loaded.bars(), 0.5f));
    loaded.step({51.125, false, Screen::Battle, 1, &fresh}, fresh, presenter, transition, {});
    CHECK(near(loaded.alpha(51.125), 0.75f) && near(loaded.bars(), 0.75f));
    loaded.step({51.25, true, Screen::Battle, 1, &fresh}, fresh, presenter, transition, {});
    CHECK(near(loaded.alpha(51.25), 1.0f) && near(loaded.bars(), 0.75f));
    auto malformed = legacy.bytes();
    malformed.push_back(0);
    loaded.load(malformed, Screen::Battle);
    loaded.step({51.25, true, Screen::Battle, 1, &fresh}, fresh, presenter, transition, {});
    CHECK(near(loaded.alpha(51.25), 1.0f) && near(loaded.bars(), 0.75f));
    loaded.load(legacy.bytes(), Screen::Battle);
    transition.story_start({.linked = true, .presentation_a = true, .presentation_b = true}, 2);
    loaded.step({52.0, false, Screen::Battle, 2, &fresh}, fresh, presenter, transition, {});
    CHECK(loaded.alpha(52.0) == 1.0f && loaded.bars() == 1.0f);
    // Reward processing can change the active mode. Resolve the camera after the change.
    bool galactic = false;
    Vec3 at{};
    StoryOverlay::Frame reward;
    reward.rewards = [&] { galactic = true; };
    reward.scene = [&] {
        StoryOverlay::Scene current;
        current.galactic = galactic;
        current.camera.center = [&](Vec3 p) { at = p; };
        current.commands = [&](const auto& active) { overlay.reward_position(active, {3, 4, 0}, false); };
        return current;
    };
    overlay.step({11.0, false, Screen::Galactic, 1, &playback}, playback, presenter, transition, reward);
    CHECK(near(at, {3, 4, 0}));
    CHECK(!overlay.camera().active() && !overlay.hides_hud() && overlay.alpha(11.0) == 0.0f);
}
#endif

void fade_test() {
    alamo::test::section("fade: black only, linear, render clock (legacy docs/re/STORY_PRESENTATION_LUA.md 1.2)");
    ScreenFade f;
    CHECK(!f.active() && f.alpha(0.0) == 0.0f);
    f.fade_out(2.0, 10.0);  // always starts from clear, ends and stays black
    CHECK(near(f.alpha(10.0), 0.0f) && near(f.alpha(11.0), 0.5f) && near(f.alpha(12.0), 1.0f) && near(f.alpha(99.0), 1.0f));
    f.fade_in(1.0, 20.0);  // always starts from black, ends clear
    CHECK(near(f.alpha(20.0), 1.0f) && near(f.alpha(20.5), 0.5f) && near(f.alpha(21.0), 0.0f) && near(f.alpha(30.0), 0.0f));
    f.fade_in(1.0, 40.0);  // a fade-in with no fade-out before it blinks to black and fades up
    CHECK(near(f.alpha(40.0), 1.0f));
    f.fade_out(1.0, 50.0);  // a fade-out right after restarts from clear, not from the current alpha
    CHECK(near(f.alpha(50.0), 0.0f) && near(f.alpha(51.0), 1.0f));
    f.fade_out(0.0, 60.0);  // t = 0: black at once
    CHECK(near(f.alpha(60.0), 1.0f));
    f.off();
    CHECK(near(f.alpha(61.0), 0.0f));
    f.on();
    CHECK(near(f.alpha(61.0), 1.0f));
    f.clear();  // a mode end clears it (1.5)
    CHECK(!f.active() && near(f.alpha(62.0), 0.0f));
}

void letterbox_test() {
    alamo::test::section("letterbox: bar-in hides the HUD until the bars are out (1.4)");
    ScreenLetterbox l;
    CHECK(!l.hud_hidden() && near(l.level(0.0), 0.0f));
    l.bar_out(1.0, 0.0);  // no bars: nothing
    CHECK(near(l.level(0.5), 0.0f));
    l.bar_in(2.0, 10.0);
    CHECK(l.hud_hidden() && near(l.level(10.0), 0.0f) && near(l.level(11.0), 0.5f) && near(l.level(12.0), 1.0f));
    l.bar_in(5.0, 11.0);  // while animating in: nothing
    CHECK(near(l.level(12.0), 1.0f));
    l.bar_out(2.0, 20.0);  // from settled: the time as given
    CHECK(near(l.level(21.0), 0.5f) && near(l.level(22.0), 0.0f));
    l.update(21.0);
    CHECK(l.hud_hidden());
    l.update(22.5);
    CHECK(!l.hud_hidden());
    l.on();
    CHECK(l.hud_hidden() && near(l.level(0.0), 1.0f));
    l.off();
    CHECK(!l.hud_hidden() && near(l.level(0.0), 0.0f));
    l.bar_in(0.0, 5.0);  // t = 0: full bars at once
    CHECK(near(l.level(5.0), 1.0f));
    l.bar_out(2.0, 6.0);  // mid-animation reversal scales the time by the fraction showing
    l.bar_in(2.0, 6.5);   // back in from 0.75
    CHECK(near(l.level(6.5), 0.75f) && near(l.level(6.5 + 0.5), 1.0f));
}

void save_test() {
    alamo::test::section("#1014: the fade and the bars are saved with the game, times relative to their clocks");
    using alamo::ByteReader;
    using alamo::ByteWriter;
    {  // a fade-out half way: saved at render time 11, loaded at 100 - still half way, black one second later
        ScreenFade f;
        f.fade_out(2.0, 10.0);
        ByteWriter w;
        f.write(w, 11.0);
        ScreenFade g;
        ByteReader r(w.bytes());
        CHECK(g.read(r, 100.0) && r.done() && g.active());
        CHECK(near(g.alpha(100.0), 0.5f) && near(g.alpha(101.0), 1.0f));
    }
    {  // black (Fade_Screen_On, or a finished fade-out) stays black; clear stays clear
        ScreenFade f;
        f.on();
        ByteWriter w;
        f.write(w, 5.0);
        ScreenFade g;
        ByteReader r(w.bytes());
        CHECK(g.read(r, 0.0) && near(g.alpha(0.0), 1.0f));
        ScreenFade c, d;
        d.on();
        ByteWriter wc;
        c.write(wc, 5.0);
        ByteReader rc(wc.bytes());
        CHECK(d.read(rc, 1.0) && !d.active() && near(d.alpha(1.0), 0.0f));
    }
    {  // a bad mode byte is refused and leaves the fade as it was
        ByteWriter w;
        w.u8(9).f64(0.0).f64(1.0);
        ScreenFade g;
        ByteReader r(w.bytes());
        CHECK(!g.read(r, 0.0) && !g.active());
    }
    {  // bars mid Letter_Box_In: saved on the overlay clock at 11 of a 2 s bar-in from 10, loaded at 50 - they continue
        ScreenLetterbox l;
        l.bar_in(2.0, 10.0);
        ByteWriter w;
        l.write(w, 11.0);
        ScreenLetterbox m;
        ByteReader r(w.bytes());
        CHECK(m.read(r, 50.0) && r.done() && m.hud_hidden());
        CHECK(near(m.level(50.0), 0.5f) && near(m.level(51.0), 1.0f));
    }
    {  // no bars loads no bars and the HUD shown
        ScreenLetterbox l, m;
        m.on();
        ByteWriter w;
        l.write(w, 3.0);
        ByteReader r(w.bytes());
        CHECK(m.read(r, 0.0) && !m.hud_hidden() && near(m.level(0.0), 0.0f));
    }
    {  // a level outside 0..1 is refused
        ByteWriter w;
        w.f32(2.0f).f32(1.0f).f64(0.0).f64(0.0).boolean(true);
        ScreenLetterbox m;
        ByteReader r(w.bytes());
        CHECK(!m.read(r, 0.0) && !m.hud_hidden());
    }
}

ScriptKeyCall call(Vec3 base, float a = 0, float b = 0, float c = 0, bool euler = false, int32_t object = -1, bool rot = false) {
    ScriptKeyCall k;
    k.base = base;
    k.a = a;
    k.b = b;
    k.c = c;
    k.euler = euler;
    k.object = object;
    k.use_rotation = rot;
    return k;
}

void camera_test() {
    alamo::test::section("camera: hold keys cut, transition keys blend with ease 0.5 / 0.5 (2.3, 2.5)");
    ScriptCamera cam;
    const ScriptCamera::Resolver none;
    CHECK(!cam.active());
    cam.set_key(true, call({1, 2, 3}), 100);  // not started: ignored
    CHECK(cam.key_count(true) == 0);
    cam.start({{0, -100, 50}, {0, 0, 0}}, 100);
    CHECK(cam.active() && cam.key_count(true) == 1 && cam.key_count(false) == 1);
    ScriptPose p = cam.pose(100, none);
    CHECK(near(p.eye, {0, -100, 50}) && near(p.target, {0, 0, 0}));
    cam.set_key(true, call({10, 20, 30}, 1, 2, 3), 130);  // a cut at clock 30: base + offset
    p = cam.pose(129, none);
    CHECK(near(p.eye, {0, -100, 50}));  // the hold key of Start until the next key's frame
    p = cam.pose(130, none);
    CHECK(near(p.eye, {11, 22, 33}));
    cam.transition_key(true, call({0, 0, 0}, 100, 0, 0), 2.0, 160);  // 60 frames: from the last key (11,22,33) to (100,0,0)
    CHECK(near(cam.pose(160, none).eye, {11, 22, 33}));
    const Vec3 mid = cam.pose(190, none).eye;  // sigma 0.5: eased 0.5
    CHECK(near(mid, {55.5f, 11.0f, 16.5f}));
    const Vec3 q = cam.pose(175, none).eye;  // sigma 0.25: 2 x 0.25^2 = 0.125
    CHECK(near(q.x, 11.0f + 0.125f * 89.0f, 1e-2f));
    CHECK(near(cam.pose(220, none).eye, {100, 0, 0}) && near(cam.pose(500, none).eye, {100, 0, 0}));  // holds after the end key
    cam.transition_key(false, call({5, 5, 5}), 0.0, 230);  // an instant: a hold key
    CHECK(near(cam.pose(230, none).target, {5, 5, 5}));
    cam.end();
    CHECK(!cam.active() && cam.key_count(true) == 0);

    alamo::test::section("camera: spherical offsets (arg 5) and attached keys follow the object");
    cam.start({{0, 0, 0}, {0, 0, 0}}, 0);
    cam.set_key(true, call({0, 0, 0}, 10, 0, 0, true), 0);  // distance 10, pitch 0, yaw 0: 10 behind (-y)
    CHECK(near(cam.pose(0, none).eye, {0, -10, 0}));
    cam.set_key(true, call({0, 0, 0}, 10, 90, 0, true), 0);  // pitch 90: straight above
    CHECK(near(cam.pose(0, none).eye, {0, 0, 10}, 1e-2f));
    cam.set_key(true, call({0, 0, 0}, 10, 0, 90, true), 0);  // yaw 90 about z
    CHECK(near(cam.pose(0, none).eye, {10, 0, 0}, 1e-2f));
    Vec3 where{100, 200, 0};
    ScriptCamera::Resolver follow = [&](int32_t object, ObjectFrame& f) {
        if (object != 7) return false;
        f.valid = true;
        f.position = where;
        return true;
    };
    cam.set_key(false, call({0, 0, 0}, 0, 0, 7, false, 7), 0);  // attached, offset z 7: look 7 above the unit
    CHECK(near(cam.pose(1, follow).target, {100, 200, 7}));
    where = {150, 250, 0};  // the object moved: the key follows it every frame
    CHECK(near(cam.pose(2, follow).target, {150, 250, 7}));
    const ScriptCamera::Resolver gone = [](int32_t, ObjectFrame&) { return false; };
    CHECK(near(cam.pose(3, gone).target, {150, 250, 7}));  // gone: the last good position
    ScriptCamera cam2;
    cam2.start({{0, 0, 0}, {0, 0, 0}}, 0);
    cam2.set_key(true, call({0, 0, 0}, 5, 0, 0, false, 7, true), 0);  // rotating frame: the offset turns with the object
    ScriptCamera::Resolver turned = [](int32_t, ObjectFrame& f) {
        f.valid = true;
        f.position = {10, 10, 0};
        f.axis[0] = {0, 1, 0};  // model +X is world +Y
        f.axis[1] = {-1, 0, 0};
        return true;
    };
    CHECK(near(cam2.pose(1, turned).eye, {10, 15, 0}));

    alamo::test::section("camera: Transition_To_Tactical_Camera, Cinematic_Zoom (2.6, 3)");
    ScriptCamera c3;
    c3.start({{0, -100, 0}, {0, 0, 0}}, 0);
    c3.to_tactical({{0, -200, 100}, {0, 0, 10}}, 2.0, 30, none);  // blend 0.25 / 0.25 over 60 frames from the pose at frame 30
    CHECK(near(c3.pose(30, none).eye, {0, -100, 0}) && c3.active());
    CHECK(near(c3.pose(90, none).eye, {0, -200, 100}) && near(c3.pose(90, none).target, {0, 0, 10}));  // clock 60: the end
    CHECK(near(c3.pose(200, none).eye, {0, -200, 100}));  // holds; the cinematic stays on until End
    const float w = shot_accel(0.5f, 0.25f, 0.25f);
    CHECK(near(c3.pose(60, none).eye.y, -100.0f + w * -100.0f, 1e-2f));
    ScriptCamera c4;
    c4.start({{0, -100, 0}, {0, 0, 0}}, 0);
    c4.zoom(1.0, 0.5, 10, none);  // half the distance in 30 frames, the target stays
    CHECK(near(c4.pose(10, none).eye, {0, -100, 0}) && near(c4.pose(40, none).eye, {0, -50, 0}) && near(c4.pose(40, none).target, {0, 0, 0}));
}

void leftovers_test() {
    alamo::test::section("#998: the overlay clock stands still while a modal dialog has focus (0x44bc90)");
    OverlayClock oc;
    oc.advance(100.0, false);  // the first call only starts it
    CHECK(near(static_cast<float>(oc.now()), 0.0f) && !oc.frozen());
    oc.advance(101.0, false);
    CHECK(near(static_cast<float>(oc.now()), 1.0f));
    oc.advance(105.0, true);  // a modal: no progress
    CHECK(near(static_cast<float>(oc.now()), 1.0f) && oc.frozen());
    oc.advance(106.5, false);  // the modal closed: only the time since the last frame counts
    CHECK(near(static_cast<float>(oc.now()), 2.5f) && !oc.frozen());
    ScreenLetterbox l;
    l.bar_in(2.0, oc.now());
    oc.advance(107.5, false);
    CHECK(near(l.level(oc.now()), 0.5f));
    oc.advance(130.0, true);
    CHECK(near(l.level(oc.now()), 0.5f));  // the bars freeze under the dialog

    alamo::test::section("#998: Rotate_Camera_To's dir picks the short (true) or the long (false) way (0x44c020)");
    CHECK(near(rotate_to_delta(90, 0, true), 90.0f) && near(rotate_to_delta(90, 0, false), -270.0f));
    CHECK(near(rotate_to_delta(270, 0, true), -90.0f) && near(rotate_to_delta(270, 0, false), 270.0f));
    CHECK(near(rotate_to_delta(180, 0, true), 180.0f) && near(rotate_to_delta(180, 0, false), 180.0f));
    CHECK(near(rotate_to_delta(-90, 0, true), -90.0f));   // -90 -> 270, then the short way
    CHECK(near(rotate_to_delta(400, 0, true), 0.0f));     // clamped to 360: a full turn taken the other way = none
    CHECK(near(rotate_to_delta(10, 350, true), -340.0f + 360.0f) && near(rotate_to_delta(10, 350, false), -340.0f));

    alamo::test::section("#998: Scroll_Camera_To in the Lua cinematic shifts both key tracks (0x4aaae0, 10 units a frame)");
    const ScriptCamera::Resolver none;
    ScriptCamera cam;
    cam.scroll_to({1, 1, 1}, -1, 0);  // not started: ignored
    CHECK(cam.key_count(true) == 0);
    cam.start({{0, -100, 50}, {0, 0, 0}}, 0);
    cam.scroll_to({100, 0, 0}, -1, 10);  // distance 100 from the last target key: 10 frames
    CHECK(near(cam.pose(10, none).eye, {0, -100, 50}) && near(cam.pose(10, none).target, {0, 0, 0}));
    CHECK(near(cam.pose(15, none).target, {50, 0, 0}) && near(cam.pose(15, none).eye, {50, -100, 50}));
    CHECK(near(cam.pose(20, none).target, {100, 0, 0}) && near(cam.pose(20, none).eye, {100, -100, 50}));
    CHECK(near(cam.pose(99, none).eye, {100, -100, 50}));
    cam.scroll_to({103, 0, 0}, -1, 100);  // under 10 units: at least one frame
    CHECK(near(cam.pose(100, none).target, {100, 0, 0}) && near(cam.pose(101, none).target, {103, 0, 0}));
    Vec3 where{200, 0, 0};
    const ScriptCamera::Resolver follow = [&](int32_t object, ObjectFrame& f) {
        if (object != 4) return false;
        f.valid = true;
        f.position = where;
        return true;
    };
    cam.scroll_to(where, 4, 200);  // attached: the end keys follow the object, the eye at the old eye-to-target offset
    CHECK(near(cam.pose(300, follow).target, {200, 0, 0}) && near(cam.pose(300, follow).eye, {200, -100, 50}));
    where = {250, 10, 0};
    CHECK(near(cam.pose(301, follow).target, {250, 10, 0}) && near(cam.pose(301, follow).eye, {250, -90, 50}));

    alamo::test::section("#998: SCROLL_CAMERA moves at 0.8 x the distance per game second, snaps within 5 (0x44a3f0)");
    RewardScroll s;
    Vec3 at;
    CHECK(!s.step(0.0, at));
    s.start({0, 0, 0}, {100, 0, 0}, 10.0);
    CHECK(s.step(10.5, at) && near(at, {40, 0, 0}));
    CHECK(s.step(10.5, at) && near(at, {40, 0, 0}));  // a pause: no game time, no move
    CHECK(s.step(11.0, at) && near(at, {80, 0, 0}) && s.active());
    CHECK(s.step(11.2, at) && near(at, {100, 0, 0}) && !s.active());  // 4 left: snapped
    s.start({5, 5, 0}, {5, 5, 0}, 0.0);  // no distance: there at once
    CHECK(s.step(0.0, at) && near(at, {5, 5, 0}) && !s.active());

    alamo::test::section("#998: the Z adjust is for model objects only (0x49d640)");
    const float v = 12.0f;
    CHECK(near(attach_z_adjust(true, nullptr), 6.0f) && near(attach_z_adjust(true, &v), 12.0f));
    CHECK(near(attach_z_adjust(false, nullptr), 0.0f) && near(attach_z_adjust(false, &v), 0.0f));
}

}  // namespace

int main() {
#ifdef ALAMO_SIM_HAVE_STORY
    overlay_test();
#endif
    fade_test();
    letterbox_test();
    camera_test();
    leftovers_test();
    save_test();
    return alamo::test::report("story_camera");
}
