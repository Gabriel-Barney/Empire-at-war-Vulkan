// Tactical camera rework tests (docs/camera-rework-proposal-v2.md):
//   Step 1: Current Controls baseline regression protection (gestures, constants, overview, End/Home, script handoffs).
//   Step 2: Tactical 360 quaternion pose, pole continuity, grab-pan, screen-coherent pan, land spring-arm & bound_delta, radar footprint.
//   Step 3: Continuous strategic zoom, overview hysteresis, selection focus (3D bounding sphere), smooth easing, script handoffs, roll bindings.
//   Step 4: LMB + RMB chord orbit, zero-leak cancellation & ChordDraining, command emission & preview cancellation.
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/tactical/spatial_tree.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/gui_menus.hpp"
#include "alamo/ui/hotkeys.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/ui/hud_radar.hpp"
#include "alamo/ui/input.hpp"
#include "alamo/ui/orders.hpp"
#include "alamo/ui/picking.hpp"

using namespace alamo;
using namespace alamo::ui;
using ::alamo::test::g_fail;

namespace {

bool nearf(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

struct FrameDriver {
    InputFrame f;
    FrameDriver(uint32_t w = 1280, uint32_t h = 720) {
        f.width = w;
        f.height = h;
        f.mouse_x = static_cast<int32_t>(w / 2);
        f.mouse_y = static_cast<int32_t>(h / 2);
        f.mouse_inside = true;
    }
    void step(float dt = 1.0f / 60.0f) {
        f.time += static_cast<double>(dt);
        f.dt = dt;
        f.buttons_pressed = 0;
        f.buttons_released = 0;
        f.buttons_cancelled = 0;
        f.wheel = 0.0f;
        f.keys_pressed = {};
        f.raw_dx = 0;
        f.raw_dy = 0;
        f.has_raw_delta = false;
        f.chord_orbit_active = false;
        f.chord_dx = 0;
        f.chord_dy = 0;
    }
    void move(int32_t x, int32_t y) {
        f.mouse_x = x;
        f.mouse_y = y;
    }
    void raw_delta(int32_t dx, int32_t dy) {
        f.raw_dx = dx;
        f.raw_dy = dy;
        f.has_raw_delta = true;
    }
    void down(Button b) {
        const uint8_t bit = button_bit(b);
        f.buttons_down |= bit;
        f.buttons_pressed |= bit;
    }
    void up(Button b) {
        const uint8_t bit = button_bit(b);
        f.buttons_down = static_cast<uint8_t>(f.buttons_down & ~bit);
        f.buttons_released |= bit;
    }
    void key(uint32_t k, bool is_down) {
        if (is_down && !f.keys_down.test(k)) f.keys_pressed.set(k, true);
        f.keys_down.set(k, is_down);
    }
};

void settle(TacticalCameraController& c, int steps = 100, float dt = 0.05f) {
    for (int i = 0; i < steps; ++i) c.step(dt);
}

CameraTuning tactical360_tuning(bool chord_orbit = false) {
    CameraTuning t;
    t.mode = TacticalCameraMode::Tactical360;
    t.chord_orbit = chord_orbit;
    return t;
}

// ---- Step 1: Baseline regression suite protecting Current Controls ----
TacticalCameraConstants tr_space_camera() {
    auto c = space_mode_defaults();
    c.pitch_default = 32;
    c.distance_min = 100;
    c.distance_max = 2900;
    c.fov_min = 25;
    c.fov_default = c.fov_max = 60;
    c.fov_per_mouse_unit = 2;
    c.overview_distance = 4000;
    c.overview_distance2 = 5000;
    return c;
}

// Eiattu 6, TR 3.5.1.3 at 2560x1440. Reconstruct the stationary cruiser's bow
// relative to the map click from its screen position at the wide and close endpoints.
float bow_x(const TacticalCameraController& cam) {
    float x = 0, y = 0;
    CHECK(project(make_view(cam.params(16.0f / 9.0f), 2560, 1440), {240, 380, -240}, x, y));
    return x;
}

void test_space_pan_response() {
    const auto c = tr_space_camera();
    const Bindings keys;
    for (int hz : {60, 120, 240}) {
        const auto pan_pixels = [&](float zoom_in, float zoom_out, bool windowed) {
            CameraTuning tuning;
            tuning.windowed = windowed;
            TacticalCameraController cam(c, UiConstants{}.tactical, tuning);
            cam.set_bounds({-5000, -5000, 5000, 5000});
            cam.set_distance(c.distance_max);
            cam.zoom(zoom_in);
            cam.zoom(-zoom_out);
            settle(cam);
            const float start = bow_x(cam);
            FrameDriver drv(2560, 1440);
            InputState in;
            const float dt = 1.0f / static_cast<float>(hz);
            for (int i = 0; i < hz; ++i) {
                drv.step(dt);
                drv.key(vk::key('D'), i < hz / 4);  // 250 ms, then coast to rest
                in.update(drv.f);
                cam.update(in, keys, dt);
            }
            return start - bow_x(cam);
        };
        // Allow for frame timing and the reconstructed depth. The middle-distance sample
        // used the midpoint key speed, the windowed samples used maximum speed.
        CHECK(nearf(pan_pixels(8, 0, true), 108, 10));   // 100, 44 degrees
        CHECK(nearf(pan_pixels(2, 0, false), 265, 30));  // 1900, 56 degrees
        CHECK(nearf(pan_pixels(8, 6, true), 391, 30));   // 2900, 56 degrees
        CHECK(nearf(pan_pixels(8, 8, true), 372, 30));   // 2900, 60 degrees
    }
}

// A wider player FOV must neither slow panning on screen (#1816) nor be narrowed by the overview (#1817), in either mode.
void test_space_fov_override() {
    const auto c = tr_space_camera();
    for (const CameraTuning& tuning : {CameraTuning{}, tactical360_tuning()}) {
        for (float distance : {100.0f, 1900.0f, 2900.0f}) {
            const auto pan_pixels = [&](float override_deg) {
                TacticalCameraController cam(c, UiConstants{}.tactical, tuning);
                cam.set_bounds({-5000, -5000, 5000, 5000});
                cam.set_fov_override(override_deg);
                cam.set_distance(distance);
                const float start = bow_x(cam);
                InputState in;
                FrameDriver drv(2560, 1440);
                drv.step();
                drv.key(vk::key('D'), true);
                in.update(drv.f);
                cam.update(in, Bindings{}, drv.f.dt);
                return start - bow_x(cam);
            };
            CHECK(nearf(pan_pixels(90), pan_pixels(0), 0.1f));
        }
    }

    // FoC's land camera keeps its default FOV at every zoom step; so does the scale.
    for (const CameraTuning& tuning : {CameraTuning{}, tactical360_tuning()}) {
        TacticalCameraController land(land_mode_defaults(), UiConstants{}.tactical, tuning);
        land.set_distance(170);
        const float data_speed = land.scroll_speed();
        land.set_fov_override(90);
        CHECK(nearf(land.scroll_speed() / data_speed, 1.0f / std::tan(27.5f * kDegToRad), 0.001f));
    }

    // Current Controls: both overview levels keep the 90 degrees, and pan at their own distance.
    TacticalCameraController classic(c);
    classic.set_distance(c.distance_max);
    const float normal_speed = classic.scroll_speed();
    CHECK(!overview_hides_interface(classic));
    classic.toggle_overview();
    CHECK(overview_hides_interface(classic));
    CHECK(nearf(classic.scroll_speed() / normal_speed, c.overview_distance / c.distance_max, 0.001f));
    classic.set_fov_override(90);
    settle(classic);
    CHECK(nearf(classic.fov_deg(), 90));
    classic.toggle_overview();
    settle(classic);
    CHECK(nearf(classic.fov_deg(), 90));

    // The overview FOVs of 60 and 70 must not narrow a 90-degree view during zoom-out.
    for (float step : {1.0f, 0.25f}) {
        TacticalCameraController cam(c, UiConstants{}.tactical, tactical360_tuning());
        cam.set_fov_override(90);
        cam.set_distance(c.distance_max);
        float x = bow_x(cam);
        for (float out = 0; out < 5; out += step) {
            cam.zoom(-step);
            for (int frame = 0; frame < 12; ++frame) {
                cam.step(step / 60);
                const float next = bow_x(cam);
                CHECK(next <= x + 0.01f);
                x = next;
            }
        }
        settle(cam);
        CHECK(nearf(cam.fov_deg(), 90) && cam.overview_level() == 2 && !overview_hides_interface(cam));
    }
}

void test_space_zoom_transition() {
    const auto c = tr_space_camera();
    for (float step : {1.0f, 0.25f}) {
        TacticalCameraController cam(c);
        cam.zoom(20);
        settle(cam);
        for (float out = 0; out < 18; out += step) {
            cam.zoom(-step);
            cam.step(0.08f * step);
        }
        CHECK(cam.overview_level() == 0);  // distance capped after six steps, FOV still widening
        settle(cam);
        CHECK(nearf(cam.fov_deg(), c.fov_max));
        CHECK(nearf(bow_x(cam), 1397, 5));
        for (int i = 1; i < c.overview_clicks; ++i) cam.zoom(-1);
        CHECK(cam.overview_level() == 0);
        cam.zoom(-1);
        CHECK(cam.overview_level() == 1);
    }

    {  // #1817: one notch in from the farther overview goes to the closer one. From there slow notches out stay (0x2cf2f0
       // drops the count after Tactical_Overview_Click_Time), and fast ones go back.
        TacticalCameraController cam(c);
        cam.toggle_overview();
        cam.toggle_overview();
        CHECK(cam.overview_level() == 2);
        cam.zoom(1);
        CHECK(cam.overview_level() == 1);
        for (int i = 0; i < 30; ++i) {
            cam.zoom(-1);
            cam.step(c.overview_click_time + 0.1f);
        }
        CHECK(cam.overview_level() == 1);
        for (int i = 0; i < c.overview_clicks; ++i) cam.zoom(-1);
        CHECK(cam.overview_level() == 2);
    }

    // The lockout itself (0x2ce520): 26 logic frames from the last notch below the maximum distance.
    for (const bool waited : {false, true}) {
        TacticalCameraController cam(c);
        cam.set_distance(2400);
        cam.zoom(-1);
        const int frames = waited ? 27 : 25;
        for (int i = 0; i < frames; ++i) cam.step(1.0f / 30);
        for (int i = 0; i < c.overview_clicks; ++i) cam.zoom(-1);
        CHECK(cam.overview_level() == (waited ? 1 : 0));
    }
}

// #1817 (0x2cf2f0, 0x2d0df0 [H]): an overview change shows the old view for the frame the dissolve captures, then the
// final view at once, which stays. The look-at stands on a hill near the map edge: the overview's wider margin moves it
// down the hill, and the overview looks at height 0 whatever the ground there does.
void test_overview_cut() {
    const float aspect = 16.0f / 9.0f, dt = 1.0f / 60;
    const auto same = [](const CameraParams& a, const CameraParams& b) {
        return nearf(a.eye.x, b.eye.x, 0.01f) && nearf(a.eye.y, b.eye.y, 0.01f) && nearf(a.eye.z, b.eye.z, 0.01f) &&
               nearf(a.target.z, b.target.z, 0.01f) && nearf(a.fov_x, b.fov_x);
    };
    TacticalCameraController cam(land_mode_defaults());
    cam.set_land_mode(true);
    cam.set_bounds({-1500, -1500, 1500, 1500});
    cam.set_terrain_height([](float x, float) { return x > 1000.0f ? 400.0f : 100.0f; });
    cam.set_look_at({1400, 0, 0});
    const auto frame = [&] {
        cam.step(dt);
        cam.bound_look_at(aspect);
        return cam.params(aspect);
    };
    CameraParams before = frame();
    for (int i = 0; i < 300; ++i) before = frame();
    CHECK(before.target.z > 100.0f);
    for (const int level : {1, 2, 1}) {
        cam.set_overview(level);
        CHECK(same(frame(), before));
        const CameraParams cut = frame();
        CHECK(!cam.overview_transitioning());
        const auto& c = cam.constants();
        CHECK(nearf(cut.distance, level == 1 ? c.overview_distance : c.overview_distance2, 0.01f));
        CHECK(nearf(cut.target.z, 0.0f));
        for (int i = 0; i < 240; ++i) CHECK(same(frame(), cut));
        before = cut;
    }
    cam.set_overview(0);
    CHECK(same(frame(), before));
    const CameraParams back = frame();
    CHECK(nearf(back.distance, cam.constants().distance_max, 0.5f) && back.target.z >= 100.0f);

    // The overview's margin (0x2d0df0): as wide as the view to the sides, and centred on the look-at.
    cam.set_bounds({-5000, -5000, 5000, 5000});
    cam.set_overview(1);
    frame();
    frame();
    const auto reach = [&](Vec3 to) {
        cam.set_look_at(to);
        cam.bound_look_at(aspect);
        return cam.look_at();
    };
    const CameraBox l = cam.limits();
    const float right = l.max_x - reach({9000, 0, 0}).x, top = l.max_y - reach({0, 9000, 0}).y;
    const float bottom = reach({0, -9000, 0}).y - l.min_y;
    CHECK(top > 100.0f && nearf(top, bottom, 0.1f) && nearf(right, aspect * top, 0.1f));
}

// #2171: Insert in Tactical 360 on a map shaped like TR's Nkllon, a platform at 800 around a pit at -200, whose edge
// margin pushes the look-at from the platform over the pit while the camera moves away.
void test_tactical360_overview_jump() {
    const float aspect = 16.0f / 9.0f;
    auto c = land_mode_defaults();
    c.use_splines = false;
    c.pitch_default = 50;
    c.distance_default = 450;
    c.distance_max = 900;
    c.overview_distance = 1350;
    c.overview_pitch = 75;
    c.overview_distance2 = 1800;
    c.overview_pitch2 = 90;
    for (const Vec3 start : {Vec3{1500, 1000, 0}, Vec3{0, 1600, 0}, Vec3{1500, -1600, 0}}) {
        TacticalCameraController cam(c, UiConstants{}.tactical, tactical360_tuning());
        cam.set_land_mode(true);
        cam.set_bounds({-2000, -2000, 2000, 2000});
        cam.set_terrain_height([](float x, float y) { return std::hypot(x, y) > 1200.0f ? 800.0f : -200.0f; });
        cam.set_fov_override(90);
        cam.set_look_at(start);
        const auto run = [&](int frames) {
            for (int i = 0; i < frames; ++i) {
                cam.step(1.0f / 60);
                cam.bound_look_at(aspect);
            }
        };
        run(300);
        const CameraParams normal = cam.params(aspect);
        const Vec3 looked_at = cam.look_at();
        const auto back = [&] {
            const CameraParams p = cam.params(aspect);
            CHECK(cam.overview_level() == 0);
            CHECK(nearf(cam.look_at().x, looked_at.x, 1) && nearf(cam.look_at().y, looked_at.y, 1));
            CHECK(nearf(p.eye.z, normal.eye.z, 2) && nearf(cam.pitch_deg(), 50, 0.1f));
        };

        // In: once the zoom is over the view stands still, and panning keeps the height.
        for (const int level : {1, 2}) {
            cam.toggle_overview();
            for (int i = 0; i < 90; ++i) {
                run(1);
                CHECK(cam.overview_level() == level);
            }
            const CameraParams p = cam.params(aspect);
            CHECK(nearf(p.target.z, 800, 1));
            for (int i = 0; i < 240; ++i) {
                run(1);
                const CameraParams q = cam.params(aspect);
                CHECK(nearf(q.eye.x, p.eye.x, 1) && nearf(q.eye.y, p.eye.y, 1) && nearf(q.eye.z, p.eye.z, 1));
            }
        }
        cam.toggle_overview();
        run(120);
        back();

        // Out with the wheel, back with the key: never below the platform.
        for (int notch = 0; notch < 20; ++notch) {
            cam.zoom(-1);
            run(4);
        }
        run(120);
        CHECK(cam.overview_level() == 2);
        cam.toggle_overview();
        for (int i = 0; i < 180; ++i) {
            run(1);
            CHECK(cam.params(aspect).eye.z > 800);
        }
        back();

        // A pan in the overview keeps the height there; the way back lands on the ground looked at.
        cam.set_overview(2);
        run(120);
        cam.pan(-looked_at.x, -looked_at.y);
        run(120);
        CHECK(nearf(cam.params(aspect).target.z, 800, 1));
        cam.set_overview(0);
        run(120);
        CHECK(nearf(cam.params(aspect).target.z, -200, 1));

        // The player's own pitch stays through the overview.
        cam.set_pitch_deg(35);
        for (int i = 0; i < 3; ++i) {
            cam.toggle_overview();
            run(120);
            CHECK(nearf(cam.pitch_deg(), 35, 0.1f));
        }
    }
}

// #2171: an overview panned over a hill keeps its height, so the look-at lies inside the hill; the camera stays above it.
void test_tactical360_overview_over_hills() {
    const float aspect = 16.0f / 9.0f;
    auto c = land_mode_defaults();
    c.use_splines = false;
    c.pitch_default = 50;
    c.distance_default = 450;
    c.distance_max = 900;
    c.overview_distance = 1350;
    c.overview_pitch = 75;
    c.overview_distance2 = 1800;
    c.overview_pitch2 = 90;
    for (const float hill : {300.0f, 800.0f, 2500.0f}) {  // the last one is higher than the overview's eye
        for (const int level : {1, 2}) {
            for (const float side : {-1.0f, 1.0f}) {  // hills left and right, behind and ahead
                for (const bool along_x : {true, false}) {
                    TacticalCameraController cam(c, UiConstants{}.tactical, tactical360_tuning());
                    cam.set_land_mode(true);
                    cam.set_bounds({-3000, -3000, 3000, 3000});
                    const auto ground = [&](float x, float y) { return (along_x ? x : y) * side > 600.0f ? hill : 0.0f; };
                    cam.set_terrain_height(ground);
                    cam.set_fov_override(90);
                    cam.set_look_at({0, 0, 0});
                    bool clear = true, on_map = true, full = true, level_height = true, no_dip = true;
                    const auto run = [&](int frames) {
                        for (int i = 0; i < frames; ++i) {
                            cam.step(1.0f / 60);
                            cam.bound_look_at(aspect);
                            const CameraParams p = cam.params(aspect);
                            clear = clear && p.eye.z > ground(p.eye.x, p.eye.y);
                            on_map = on_map && std::fabs(p.target.x) <= 3000 && std::fabs(p.target.y) <= 3000;
                        }
                    };
                    run(120);
                    cam.set_overview(level);
                    run(120);
                    const float distance = cam.params(aspect).distance, eye_z = cam.params(aspect).eye.z;
                    for (int i = 0; i < 240; ++i) {  // 4 s against the map edge
                        cam.pan(along_x ? 20 * side : 0.0f, along_x ? 0.0f : 20 * side);
                        run(1);
                        const CameraParams p = cam.params(aspect);
                        full = full && nearf(p.distance, distance, 1);
                        level_height = level_height && (hill > 2000 || nearf(p.eye.z, eye_z, 1));
                    }
                    CHECK(clear);
                    CHECK(on_map);
                    CHECK(full);
                    CHECK(level_height);
                    const Vec3 at = cam.look_at();
                    CHECK((along_x ? at.x : at.y) * side > 1000);
                    cam.set_overview(0);
                    for (int i = 0; i < 180; ++i) {
                        run(1);
                        no_dip = no_dip && cam.params(aspect).distance > 895;
                    }
                    CHECK(clear);
                    CHECK(no_dip);
                    CHECK(nearf(cam.params(aspect).target.z, hill, 1) && nearf(cam.params(aspect).distance, 900, 1));
                }
            }
        }
    }
}

void test_current_controls_baseline() {
    const Bindings keys;

    {
        const TacticalCameraConstants sp = space_mode_defaults();
        const TacticalCameraConstants ln = land_mode_defaults();
        CHECK(sp.name == "Space_Mode" && nearf(sp.pitch_default, 50.0f) && nearf(sp.distance_default, 1000.0f) &&
              nearf(sp.distance_min, 200.0f) && nearf(sp.distance_max, 1900.0f) && !sp.use_splines &&
              !sp.location_follows_terrain);
        CHECK(ln.name == "Land_Mode" && nearf(ln.pitch_default, 50.0f) && nearf(ln.distance_default, 460.0f) &&
              nearf(ln.distance_min, 170.0f) && nearf(ln.distance_max, 460.0f) && ln.use_splines &&
              ln.location_follows_terrain && nearf(ln.min_height_above_terrain, 20.0f));
    }

    {
        TacticalCameraController cam(space_mode_defaults());
        CHECK(!cam.tactical360());  // Current Controls is the rollout default
        cam.set_bounds({-5000, -5000, 5000, 5000});
        cam.set_distance(1000.0f);
        InputState in;
        FrameDriver drv(800, 600);

        drv.step(0.0f);
        in.update(drv.f);
        cam.update(in, keys, 0.0f);

        drv.step(0.0f);
        drv.down(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, 0.0f);
        drv.step(0.0f);
        drv.move(420, 300);
        in.update(drv.f);
        cam.update(in, keys, 0.0f);
        CHECK(cam.drag() == TacticalCameraController::Drag::Pan && !cam.wants_cursor_lock());
        CHECK(nearf(cam.look_at().x, 100.0f, 1e-2f));

        drv.step(0.0f);
        drv.key(vk::kControl, true);
        drv.move(440, 290);
        in.update(drv.f);
        cam.update(in, keys, 0.0f);
        CHECK(cam.drag() == TacticalCameraController::Drag::Rotate && !cam.wants_cursor_lock());
        const float yaw_after_drag = cam.yaw_deg();
        CHECK(yaw_after_drag > 0.0f);

        drv.step(0.0f);
        drv.key(vk::kControl, false);
        drv.up(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, 0.0f);
        CHECK(nearf(cam.yaw_deg(), yaw_after_drag, 1e-4f));

        // Unmoved MMB click resets orientation in Current Controls
        const Vec3 look_before = cam.look_at();
        drv.step(0.0f);
        drv.down(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, 0.0f);
        drv.step(0.0f);
        drv.up(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, 0.0f);
        CHECK(nearf(cam.yaw_deg(), 0.0f) && nearf(cam.pitch_deg(), 50.0f) && nearf(cam.look_at().x, look_before.x));

        const uint32_t ov0 = cam.overview_changes();
        cam.toggle_overview();
        CHECK(cam.overview_level() == 1 && cam.overview_changes() == ov0 + 1);
        cam.toggle_overview();
        CHECK(cam.overview_level() == 2 && cam.overview_changes() == ov0 + 2);
        cam.toggle_overview();
        CHECK(cam.overview_level() == 0 && cam.overview_changes() == ov0 + 3);
    }

    {
        TacticalCameraController cam(space_mode_defaults());
        cam.set_bounds({-3000, -3000, 3000, 3000});
        cam.set_home({250.0f, -150.0f, 0.0f});
        cam.set_look_at({900.0f, 400.0f, 0.0f});
        cam.rotate(45.0f, -15.0f);
        cam.roll(20.0f);
        cam.set_distance(500.0f);
        CHECK(!cam.pitch_yaw_at_defaults());
        cam.reset_pitch_yaw();
        CHECK(cam.pitch_yaw_at_defaults() && nearf(cam.distance(), 500.0f));
        cam.rotate(30.0f, 10.0f);
        cam.reset();
        CHECK(nearf(cam.yaw_deg(), 0.0f) && nearf(cam.pitch_deg(), 50.0f) && nearf(cam.distance(), 1900.0f) &&
              nearf(cam.look_at().x, 900.0f));
        cam.rotate(-25.0f, 5.0f);
        cam.home();
        CHECK(nearf(cam.yaw_deg(), 0.0f) && nearf(cam.look_at().x, 250.0f) && nearf(cam.look_at().y, -150.0f));
    }

    {
        TacticalCameraController land(land_mode_defaults());
        land.set_land_mode(true);
        land.set_bounds({-2000, -2000, 2000, 2000});
        land.set_look_at({0, 0, 0});
        land.set_terrain_height([](float /*x*/, float y) { return y < -100.0f ? 500.0f : 0.0f; });
        const CameraParams p = land.params(4.0f / 3.0f);
        CHECK(p.eye.z >= 520.0f - 1e-2f && p.target.z > 0.0f);
    }
}

// ---- Step 2: Tactical 360 quaternion pose, pole continuity, grab-pan, pan coherence, terrain, radar ----
void test_tactical360_pose_and_pan() {
    const Bindings keys;

    // 1. Ctrl+MMB orbit across both poles (zenith and nadir) + pole continuity (drag_up_sign latched mid-drag)
    {
        TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        cam.set_bounds({-5000, -5000, 5000, 5000});
        InputState in;
        FrameDriver drv(1280, 720);

        drv.step(1.0f / 60.0f);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);

        // Start Ctrl+MMB drag while upright (up.z > 0), pitch across zenith (+90 -> +120, inverted)
        drv.step(1.0f / 60.0f);
        drv.key(vk::kControl, true);
        drv.down(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        CHECK(cam.drag() == TacticalCameraController::Drag::Rotate && cam.wants_cursor_lock());

        // Sweep vertically down (dy > 0 raises pitch) past zenith into inverted view
        for (int i = 0; i < 6; ++i) {
            drv.step(1.0f / 60.0f);
            drv.raw_delta(0, 60);  // raises pitch past 90 deg
            in.update(drv.f);
            cam.update(in, keys, drv.f.dt);
        }
        const CameraParams inv = cam.params(16.0f / 9.0f);
        CHECK(inv.up.z < -0.1f);  // cleanly inverted over zenith

        // Still in the SAME drag: horizontal drag right (+dx) must keep turning in the SAME world-Z direction (drag_up_sign held!)
        const Vec3 f_before = tactical::Vec3{inv.target.x - inv.eye.x, inv.target.y - inv.eye.y, inv.target.z - inv.eye.z};
        drv.step(1.0f / 60.0f);
        drv.raw_delta(80, 0);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        const CameraParams after_same = cam.params(16.0f / 9.0f);
        const Vec3 f_after = {after_same.target.x - after_same.eye.x, after_same.target.y - after_same.eye.y,
                              after_same.target.z - after_same.eye.z};
        // Cross product z-component of (f_before x f_after) < 0 means clockwise around +Z (same sign as upright)
        const float cross_same_z = f_before.x * f_after.y - f_before.y * f_after.x;
        CHECK(cross_same_z < -1e-2f);

        // Release drag, start a NEW drag while inverted: drag_up_sign flips to -1 so screen-right matches screen direction
        drv.step(1.0f / 60.0f);
        drv.up(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        CHECK(cam.drag() == TacticalCameraController::Drag::None && !cam.wants_cursor_lock());

        drv.step(1.0f / 60.0f);
        drv.down(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        const CameraParams inv2 = cam.params(16.0f / 9.0f);
        const Vec3 f2_before = {inv2.target.x - inv2.eye.x, inv2.target.y - inv2.eye.y, inv2.target.z - inv2.eye.z};
        drv.step(1.0f / 60.0f);
        drv.raw_delta(80, 0);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        const CameraParams after_new = cam.params(16.0f / 9.0f);
        const Vec3 f2_after = {after_new.target.x - after_new.eye.x, after_new.target.y - after_new.eye.y,
                               after_new.target.z - after_new.eye.z};
        const float cross_new_z = f2_before.x * f2_after.y - f2_before.y * f2_after.x;
        CHECK(cross_new_z > 1e-2f);  // flipped sign on new drag while inverted so horizontal drag matches screen direction

        // Sweep through nadir (-90 deg) as well
        for (int i = 0; i < 16; ++i) {
            drv.step(1.0f / 60.0f);
            drv.raw_delta(0, -60);
            in.update(drv.f);
            cam.update(in, keys, drv.f.dt);
            const CameraParams p = cam.params(16.0f / 9.0f);
            CHECK(std::isfinite(p.eye.x) && std::isfinite(p.eye.y) && std::isfinite(p.eye.z));
            const float ulen = std::sqrt(p.up.x * p.up.x + p.up.y * p.up.y + p.up.z * p.up.z);
            CHECK(nearf(ulen, 1.0f, 1e-3f));
        }

        // Alt + MMB drives smooth analog roll
        drv.step(1.0f / 60.0f);
        drv.key(vk::kControl, false);
        drv.key(vk::kAlt, true);
        drv.raw_delta(160, 0);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        CHECK(cam.drag() == TacticalCameraController::Drag::Roll && cam.wants_cursor_lock());
        CHECK(std::fabs(cam.roll_deg()) > 10.0f);

        // Release and test unmoved MMB click: NO camera action (does not reset!)
        const float yaw_keep = cam.yaw_deg();
        const float roll_keep = cam.roll_deg();
        drv.step(1.0f / 60.0f);
        drv.key(vk::kAlt, false);
        drv.up(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);

        drv.step(1.0f / 60.0f);
        drv.down(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        drv.step(1.0f / 60.0f);
        drv.up(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        CHECK(nearf(cam.yaw_deg(), yaw_keep, 1e-3f) && nearf(cam.roll_deg(), roll_keep, 1e-3f));
    }

    // 2. MMB 1:1 ground-locked grab-pan accuracy (< 1 px reprojection error) across zoom levels in space & land
    for (bool land : {false, true}) {
        for (float test_dist : {350.0f, 1000.0f, 2200.0f}) {
            TacticalCameraConstants cc = land ? land_mode_defaults() : space_mode_defaults();
            TacticalCameraController cam(cc, UiConstants{}.tactical, tactical360_tuning());
            cam.set_land_mode(land);
            cam.set_bounds({-4000, -4000, 4000, 4000});
            if (land) {
                cam.set_terrain_height([](float x, float y) { return 25.0f * std::sin(x * 0.002f) + 15.0f * std::cos(y * 0.002f); });
            }
            cam.set_distance(std::clamp(test_dist, cam.strategic_distance_min(), cam.strategic_distance_max()));
            cam.set_yaw_deg(25.0f);

            InputState in;
            FrameDriver drv(1280, 720);
            const float aspect = 1280.0f / 720.0f;

            // Grab point at (520, 410)
            drv.step(1.0f / 60.0f);
            drv.move(520, 410);
            in.update(drv.f);
            cam.update(in, keys, drv.f.dt);

            // Compute exact initial world point under (520, 410)
            const View v0 = make_view(cam.params(aspect), 1280, 720);
            const tactical::Ray r0 = pixel_ray(v0, 520, 410);
            Vec3 anchor{};
            if (!land) {
                CHECK(ray_plane_z(r0, cam.look_at().z, anchor));
            } else {
                // Match terrain surface hit
                auto hfn = [](float x, float y) { return 25.0f * std::sin(x * 0.002f) + 15.0f * std::cos(y * 0.002f); };
                float t_prev = 0.0f;
                const float rlen = std::sqrt(tactical::dot(r0.dir, r0.dir));
                const Vec3 d = r0.dir * (1.0f / rlen);
                float f_prev = r0.origin.z - hfn(r0.origin.x, r0.origin.y);
                for (int i = 1; i <= 256; ++i) {
                    const float t = 5000.0f * static_cast<float>(i) / 256.0f;
                    const Vec3 p = r0.origin + d * t;
                    const float f = p.z - hfn(p.x, p.y);
                    if (f_prev > 0.0f && f <= 0.0f) {
                        float lo = t_prev, hi = t;
                        for (int b = 0; b < 12; ++b) {
                            const float m = 0.5f * (lo + hi);
                            const Vec3 mp = r0.origin + d * m;
                            if (mp.z - hfn(mp.x, mp.y) > 0.0f) lo = m;
                            else hi = m;
                        }
                        const Vec3 hp = r0.origin + d * (0.5f * (lo + hi));
                        anchor = {hp.x, hp.y, hfn(hp.x, hp.y)};
                        break;
                    }
                    t_prev = t;
                    f_prev = f;
                }
            }

            drv.step(1.0f / 60.0f);
            drv.down(Button::Middle);
            in.update(drv.f);
            cam.update(in, keys, drv.f.dt);

            // Drag pointer to (710, 320) across several frames
            for (int step_i = 1; step_i <= 4; ++step_i) {
                drv.step(1.0f / 60.0f);
                const int32_t tx = 520 + (710 - 520) * step_i / 4;
                const int32_t ty = 410 + (320 - 410) * step_i / 4;
                drv.move(tx, ty);
                in.update(drv.f);
                cam.update(in, keys, drv.f.dt);
                const View v1 = make_view(cam.params(aspect), 1280, 720);
                float sx = 0.0f, sy = 0.0f;
                CHECK(project(v1, anchor, sx, sy));
                const float err_px = std::hypot(sx - (static_cast<float>(tx) + 0.5f), sy - (static_cast<float>(ty) + 0.5f));
                CHECK(err_px < 1.0f);  // sub-pixel grab-pan accuracy
            }
        }
    }

    // 3. Grab-pan map-bounds clamping (zero hidden offset snap) & grazing-ray fallback
    {
        TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        cam.set_bounds({-500, -500, 500, 500});  // limits = [-800, 800] (buffers -300)
        cam.set_look_at({750.0f, 0.0f, 0.0f});
        InputState in;
        FrameDriver drv(1280, 720);
        drv.step(1.0f / 60.0f);
        drv.move(640, 360);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);

        drv.step(1.0f / 60.0f);
        drv.down(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);

        // Drag far left (pushes look_at toward +X max bound 800 and clamps)
        drv.step(1.0f / 60.0f);
        drv.move(200, 360);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        CHECK(nearf(cam.look_at().x, 800.0f, 1.0f));

        // Immediately drag back right by 40 px: must start moving back immediately (zero accumulated hidden offset!)
        drv.step(1.0f / 60.0f);
        drv.move(240, 360);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        CHECK(cam.look_at().x < 790.0f);

        // Grazing ray fallback: pitch horizontally (0 deg) so center ray is parallel to z=0
        drv.step(1.0f / 60.0f);
        drv.up(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        cam.set_look_at({0, 0, 0});
        cam.set_pitch_deg(0.0f);
        drv.step(1.0f / 60.0f);
        drv.move(640, 360);
        drv.down(Button::Middle);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        drv.step(1.0f / 60.0f);
        drv.move(700, 360);
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        CHECK(std::isfinite(cam.look_at().x) && cam.look_at().x < -10.0f);  // smooth camera-relative fallback
    }

    // 4. Screen-coherent WASD pan across normal, zenith, inverted, rolled, and degenerate (pitch=0, roll=90)
    {
        TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        cam.set_bounds({-5000, -5000, 5000, 5000});
        // Sweep pitch from -90 -> 0 -> +50 -> +90 -> +130 with yaw=0, roll=0: D must ALWAYS move +X, W must ALWAYS move +Y
        for (float p : {-90.0f, -45.0f, 0.0f, 50.0f, 90.0f, 130.0f}) {
            cam.set_look_at({0, 0, 0});
            cam.set_yaw_deg(0.0f);
            cam.set_pitch_deg(p);
            cam.pan(100.0f, 0.0f);
            CHECK(nearf(cam.look_at().x, 100.0f, 1e-2f) && nearf(cam.look_at().y, 0.0f, 1e-2f));
            cam.set_look_at({0, 0, 0});
            cam.pan(0.0f, 100.0f);
            CHECK(nearf(cam.look_at().x, 0.0f, 1e-2f) && nearf(cam.look_at().y, 100.0f, 1e-2f));
        }
        // Degenerate projection (pitch=0, roll=90): carries stable heading with zero NaN or reversal
        cam.reset();
        cam.set_look_at({0, 0, 0});
        cam.set_yaw_deg(0.0f);
        cam.set_pitch_deg(0.0f);
        cam.roll(90.0f);
        cam.pan(100.0f, 0.0f);
        CHECK(std::isfinite(cam.look_at().x) && nearf(cam.look_at().x, 100.0f, 1e-2f));
    }

    // 5. Smooth bound_delta() across 0 deg and 90 deg on land (no pivot snaps)
    {
        TacticalCameraController land(land_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        land.set_land_mode(true);
        land.set_bounds({-1000, -1000, 1000, 1000});
        land.set_look_at({0.0f, 950.0f, 0.0f});
        float prev_y = land.params(16.0f / 9.0f).target.y;
        float max_jump = 0.0f;
        for (int deg = -10; deg <= 110; ++deg) {
            land.set_pitch_deg(static_cast<float>(deg));
            const float cur_y = land.params(16.0f / 9.0f).target.y;
            if (deg > -10) max_jump = std::max(max_jump, std::fabs(cur_y - prev_y));
            prev_y = cur_y;
        }
        CHECK(max_jump < 25.0f);  // smooth fade across 0 deg and 90 deg (no sudden jump!)
    }

    // 6. Land spring-arm terrain clearance: pivot stays grounded, arm shortens & restores smoothly
    {
        TacticalCameraController land(land_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        land.set_land_mode(true);
        land.set_bounds({-2000, -2000, 2000, 2000});
        land.set_look_at({0, 0, 0});
        // Tall ridge behind camera (y < -150 is 400 high), flat at pivot (y == 0 -> height 0)
        land.set_terrain_height([](float /*x*/, float y) { return y < -150.0f ? 400.0f : 0.0f; });
        const CameraParams obstructed = land.params(16.0f / 9.0f);
        CHECK(nearf(obstructed.target.z, 0.0f, 1e-2f));  // pivot stays strictly grounded!
        CHECK(obstructed.distance < land.distance());    // arm shortened to stay clear of ridge
        const float ridge_h = obstructed.eye.y < -150.0f ? 400.0f : 0.0f;
        CHECK(obstructed.eye.z >= ridge_h + 20.0f - 0.5f);

        // Even pitching down below terrain (-20 deg): pivot stays grounded and eye is lifted clear
        land.set_pitch_deg(-20.0f);
        const CameraParams underground_req = land.params(16.0f / 9.0f);
        CHECK(nearf(underground_req.target.z, 0.0f, 1e-2f));
        const float h_under = underground_req.eye.y < -150.0f ? 400.0f : 0.0f;
        CHECK(underground_req.eye.z >= h_under + 20.0f - 0.5f);

        // Rotate away from ridge (yaw 180 -> eye at +Y, clear): spring arm restores smoothly toward full distance
        land.set_pitch_deg(50.0f);
        land.step(0.016f);  // engage spring arm state while obstructed
        const float short_d = land.params(16.0f / 9.0f).distance;
        land.set_yaw_deg(180.0f);
        land.step(0.05f);
        const float mid_d = land.params(16.0f / 9.0f).distance;
        CHECK(mid_d > short_d && mid_d < land.distance());  // smooth restoration, not instant snap
        settle(land);
        CHECK(nearf(land.params(16.0f / 9.0f).distance, land.distance(), 1.0f));
    }

    // 7. Radar footprint clipping & heading indicator across shallow, rolled, inverted, and upward-looking views
    {
        TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        const auto check_ccw = [](const RadarFootprint& fp) {
            double area2 = 0.0;
            for (uint32_t i = 0; i < fp.count; ++i) {
                const Vec2f& a = fp.verts[i];
                const Vec2f& b = fp.verts[(i + 1) % fp.count];
                area2 += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
            }
            return area2 > 0.0;
        };

        // Normal view: 4-vertex CCW quad
        {
            const View v = make_view(cam.params(16.0f / 9.0f), 1280, 720);
            const RadarFootprint fp = tactical_radar_footprint(v, 0.0f, cam.look_at(), 12000.0f);
            CHECK(fp.has_polygon && fp.count == 4 && check_ccw(fp));
        }
        // Shallow grazing view (pitch 5 deg): bounded clipped polygon, zero bowtie, CCW
        {
            cam.set_pitch_deg(5.0f);
            const View v = make_view(cam.params(16.0f / 9.0f), 1280, 720);
            const RadarFootprint fp = tactical_radar_footprint(v, 0.0f, cam.look_at(), 10000.0f);
            CHECK(fp.has_polygon && fp.count >= 3 && fp.count <= 5 && check_ccw(fp));
            for (uint32_t i = 0; i < fp.count; ++i)
                CHECK(std::hypot(fp.verts[i].x, fp.verts[i].y) <= 15000.0f);
        }
        // Rolled 45 deg and inverted 120 deg: CCW polygon
        for (const auto& [p, r] : std::vector<std::pair<float, float>>{{50.0f, 45.0f}, {50.0f, 180.0f}, {120.0f, 0.0f}}) {
            cam.reset();
            cam.set_pitch_deg(p);
            cam.roll(r);
            const View v = make_view(cam.params(16.0f / 9.0f), 1280, 720);
            const RadarFootprint fp = tactical_radar_footprint(v, 0.0f, cam.look_at(), 10000.0f);
            CHECK(fp.has_polygon && fp.count >= 3 && check_ccw(fp));
        }
        // Looking upward away from ground plane in space (eye above ground looking straight up): fallback heading indicator!
        {
            CameraParams up_p = cam.params(16.0f / 9.0f);
            up_p.eye = {100.0f, 200.0f, 500.0f};
            up_p.target = {100.0f, 200.0f, 1500.0f};
            up_p.up = {0.0f, 1.0f, 0.0f};
            const View v = make_view(up_p, 1280, 720);
            const RadarFootprint fp = tactical_radar_footprint(v, 0.0f, {100.0f, 200.0f, 0.0f}, 10000.0f);
            CHECK(!fp.has_polygon && nearf(fp.pivot.x, 100.0f) && nearf(fp.pivot.y, 200.0f));
            CHECK(nearf(std::hypot(fp.heading.x, fp.heading.y), 1.0f, 1e-3f));
        }
        // Inverted view (pitch 135 deg, yaw 0): forward looks south (-Y), so heading must point south (not backwards north!)
        {
            cam.reset();
            cam.set_pitch_deg(135.0f);
            const View v = make_view(cam.params(16.0f / 9.0f), 1280, 720);
            const RadarFootprint fp = tactical_radar_footprint(v, 0.0f, cam.look_at(), 10000.0f);
            CHECK(fp.heading.y < -0.9f);
        }
    }

    // 8. Land sloped/hilly heightmap MMB grab-pan: grabbed terrain point reprojects back under pointer within 1 px
    {
        TacticalCameraController land(land_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        land.set_land_mode(true);
        land.set_bounds({-3000, -3000, 3000, 3000});
        const auto hill = [](float x, float y) { return 40.0f * std::sin(x / 250.0f) + 30.0f * std::cos(y / 200.0f); };
        land.set_terrain_height(hill);
        land.set_look_at({0.0f, 0.0f, hill(0.0f, 0.0f)});
        for (float d : {220.0f, 460.0f, 900.0f}) {
            land.set_distance(d);
            FrameDriver drv(1280, 720);
            InputState in;
            drv.step(1.0f / 60.0f);
            drv.move(740, 390);
            drv.down(Button::Middle);
            in.update(drv.f);
            land.update(in, keys, drv.f.dt);

            // Ray-march initial terrain point under (740, 390)
            const View v0 = make_view(land.params(16.0f / 9.0f), 1280, 720);
            const tactical::Ray r0 = pixel_ray(v0, 740, 390);
            const float dlen = std::sqrt(r0.dir.x * r0.dir.x + r0.dir.y * r0.dir.y + r0.dir.z * r0.dir.z);
            const Vec3 dir{r0.dir.x / dlen, r0.dir.y / dlen, r0.dir.z / dlen};
            Vec3 anchor{};
            bool found = false;
            float t_prev = 0.0f;
            float f_prev = r0.origin.z - hill(r0.origin.x, r0.origin.y);
            for (int s = 1; s <= 128; ++s) {
                const float t = 3000.0f * static_cast<float>(s) / 128.0f;
                const float x = r0.origin.x + dir.x * t, y = r0.origin.y + dir.y * t, z = r0.origin.z + dir.z * t;
                const float f = z - hill(x, y);
                if (f_prev > 0.0f && f <= 0.0f) {
                    float lo = t_prev, hi = t;
                    for (int b = 0; b < 12; ++b) {
                        const float m = 0.5f * (lo + hi);
                        const float mx = r0.origin.x + dir.x * m, my = r0.origin.y + dir.y * m, mz = r0.origin.z + dir.z * m;
                        if (mz - hill(mx, my) > 0.0f) lo = m;
                        else hi = m;
                    }
                    const float th = 0.5f * (lo + hi);
                    anchor = {r0.origin.x + dir.x * th, r0.origin.y + dir.y * th, hill(r0.origin.x + dir.x * th, r0.origin.y + dir.y * th)};
                    found = true;
                    break;
                }
                t_prev = t;
                f_prev = f;
            }
            CHECK(found);

            drv.step(1.0f / 60.0f);
            drv.move(560, 290);
            in.update(drv.f);
            land.update(in, keys, drv.f.dt);
            const View v1 = make_view(land.params(16.0f / 9.0f), 1280, 720);
            float sx = 0.0f, sy = 0.0f;
            CHECK(project(v1, anchor, sx, sy));
            CHECK(std::hypot(sx - 560.0f, sy - 290.0f) <= 1.0f);

            drv.step(1.0f / 60.0f);
            drv.up(Button::Middle);
            in.update(drv.f);
            land.update(in, keys, drv.f.dt);
        }
    }

    // At a vertical view the land frustum margin vanishes. A clipped grab re-anchors, a clipped zoom lets go.
    for (bool land : {false, true}) {
        TacticalCameraConstants cc = land ? land_mode_defaults() : space_mode_defaults();
        cc.side_bounds_buffer = 0;
        TacticalCameraController cam(cc, UiConstants{}.tactical, tactical360_tuning());
        cam.set_land_mode(land);
        cam.set_bounds({-1000, -1000, 1000, 1000});
        cam.set_distance(460.0f);
        cam.set_yaw_deg(0.0f);
        cam.set_pitch_deg(89.0f);
        const auto slope = [](float x, float) { return x * 0.05f; };
        if (land) cam.set_terrain_height(slope);
        cam.set_look_at({995, 0, land ? 49.75f : 0.0f});
        FrameDriver drv;
        InputState in;
        const auto update = [&] {
            in.update(drv.f);
            cam.update(in, keys, drv.f.dt);
            drv.step();
        };
        drv.step();
        drv.down(Button::Middle);
        update();
        drv.move(320, 360);
        update();
        CHECK(nearf(cam.look_at().x, 1000.0f, 0.1f));
        if (land) CHECK(nearf(cam.look_at().z, 50.0f, 0.1f));
        drv.move(340, 360);
        update();
        CHECK(cam.look_at().x < 999.0f);
        drv.up(Button::Middle);
        update();
        cam.set_look_at({1000, 0, land ? 50.0f : 0.0f});
        for (int i = 0; i < 90; ++i) update();  // let the terrain height settle before zooming
        drv.move(1080, 360);
        drv.f.wheel = 4.0f;
        update();
        update();
        CHECK(nearf(cam.look_at().x, 1000.0f, 0.1f));
        cam.set_bounds({-2000, -2000, 2000, 2000});
        for (int i = 0; i < 30; ++i) update();
        CHECK(cam.distance() < 460.0f && nearf(cam.look_at().x, 1000.0f, 0.1f));
    }

    // 9. #1182 land: a steady Ctrl+MMB pitch drag stops where the eye would go under the terrain. The drawn forward never
    // jumps (it snapped 40-95 degrees when the orientation kept turning under the ground while params_360 drew a lifted
    // pose) and the eye stays clear of the ground; dragging back pitches away from it again.
    {
        TacticalCameraController land(land_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        land.set_land_mode(true);
        land.set_bounds({-3000, -3000, 3000, 3000});
        land.set_terrain_height([](float, float) { return 0.0f; });
        land.set_look_at({0.0f, 0.0f, 0.0f});
        land.set_distance(460.0f);
        FrameDriver drv(1280, 720);
        InputState in;
        drv.step(1.0f / 60.0f);
        drv.move(640, 200);
        drv.key(vk::kControl, true);
        drv.down(Button::Middle);
        in.update(drv.f);
        land.update(in, keys, drv.f.dt);
        Vec3 prev = make_view(land.params(16.0f / 9.0f), 1280, 720).forward;
        float max_step = 0.0f, min_eye = 1e9f;
        for (int i = 0; i < 2; ++i) {
            for (int k = 0; k < 90; ++k) {
                drv.step(1.0f / 60.0f);
                drv.move(640, 200 + (i == 0 ? 1 : 89) * 18 + (i == 0 ? k : -k) * 18);
                in.update(drv.f);
                land.update(in, keys, drv.f.dt);
                const View v = make_view(land.params(16.0f / 9.0f), 1280, 720);
                const float c = std::clamp(prev.x * v.forward.x + prev.y * v.forward.y + prev.z * v.forward.z, -1.0f, 1.0f);
                max_step = std::max(max_step, std::acos(c) * 57.29578f);
                min_eye = std::min(min_eye, v.eye.z);
                prev = v.forward;
            }
        }
        CHECK(max_step < 15.0f);
        CHECK(min_eye >= 0.0f);
        drv.up(Button::Middle);
    }
}

// ---- Step 3: Continuous zoom, overview hysteresis, selection focus, smooth easing, script handoffs ----
void test_tactical360_zoom_focus_and_scripts() {
    const Bindings keys;

    // 1. Continuous multiplicative zoom across normal + overview levels, zero FrameEffectAlpha flash on scroll, hysteresis
    {
        TacticalCameraController sp(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        const uint32_t changes0 = sp.overview_changes();
        const float d0 = sp.distance();
        sp.zoom(-1.0f);  // 1 notch out -> multiplicative * 1.15
        CHECK(nearf(sp.target_distance(), d0 * 1.15f, 0.5f));
        // Scroll smoothly all the way to overview 2
        for (int i = 0; i < 12; ++i) sp.zoom(-1.0f);
        settle(sp);
        CHECK(nearf(sp.distance(), 2900.0f, 1.0f));
        CHECK(sp.overview_level() == 2);
        CHECK(sp.fov_deg() > 68.0f);  // smoothly interpolated FOV toward overview_fov2 (70)
        CHECK(sp.overview_changes() == changes0);  // ZERO FrameEffectAlpha flashes during smooth scroll!

        // Hysteresis around overview 1/2 threshold (mid = 2550, band = +-56): small oscillation around 2550 does not flip
        sp.set_distance(2560.0f);
        CHECK(sp.overview_level() == 2);
        sp.set_distance(2530.0f);  // still inside hysteresis band [2494, 2606] -> stays level 2!
        CHECK(sp.overview_level() == 2);
        sp.set_distance(2450.0f);  // below band -> cleanly drops to level 1
        CHECK(sp.overview_level() == 1);
        sp.set_distance(2580.0f);  // inside band -> stays level 1!
        CHECK(sp.overview_level() == 1);
        sp.set_distance(2650.0f);  // above band -> enters level 2
        CHECK(sp.overview_level() == 2);

        // Discrete Insert toggle DOES increment overview_changes()
        sp.toggle_overview();
        CHECK(sp.overview_level() == 0 && sp.overview_changes() == changes0 + 1);
    }

    // 2. Scripted Zoom_Camera (set_distance_target) exact accuracy unaffected by multiplicative wheel zoom
    {
        TacticalCameraController sp(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        sp.set_distance_target(725.0f);
        CHECK(nearf(sp.target_distance(), 725.0f, 1e-3f));
        settle(sp);
        CHECK(nearf(sp.distance(), 725.0f, 0.5f));
    }

    // 2b. Scripted Rotate_Camera_To / Rotate_Camera_By (app_story_camera.cpp: set_yaw_deg each frame) from a pitched,
    // rolled Tactical 360 pose (#1182): the yaw lands where the script asks, the pivot stays, nothing turns NaN.
    {
        TacticalCameraController sp(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        sp.set_look_at({300.0f, -200.0f, 0.0f});
        sp.rotate(0.0f, 20.0f);
        sp.roll(25.0f);
        for (float y : {0.0f, 90.0f, 200.0f, 350.0f, 10.0f}) {
            sp.set_yaw_deg(y);
            CHECK(std::isfinite(sp.yaw_deg()) && nearf(std::fabs(std::remainder(sp.yaw_deg() - y, 360.0f)), 0.0f, 0.5f));
            CHECK(nearf(sp.look_at().x, 300.0f, 1e-2f) && nearf(sp.look_at().y, -200.0f, 1e-2f));
        }
    }

    // 3. Land pitch spline automatic vs manual pitch + Backslash / End / Home re-engaging automatic pitch
    {
        TacticalCameraController land(land_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        land.set_land_mode(true);
        land.set_bounds({-3000, -3000, 3000, 3000});
        land.set_home({100.0f, -200.0f, 0.0f});
        land.set_look_at({600.0f, 500.0f, 0.0f});
        const float p_far = land.pitch_deg();
        land.zoom(8.0f);  // zoom in
        settle(land);
        CHECK(land.pitch_deg() < p_far - 5.0f);  // spline lowered pitch automatically

        // Player manually pitches -> spline stops overriding pitch on zoom
        land.rotate(0.0f, 20.0f);
        const float p_manual = land.pitch_deg();
        land.zoom(-8.0f);
        settle(land);
        CHECK(nearf(land.pitch_deg(), p_manual, 0.5f));

        // Backslash (Level Horizon) re-engages automatic pitch while keeping pivot and yaw
        land.set_yaw_deg(40.0f);
        land.roll(25.0f);
        land.level_horizon();
        settle(land);
        CHECK(nearf(land.roll_deg(), 0.0f, 0.5f));
        CHECK(nearf(land.yaw_deg(), 40.0f, 1.0f));
        CHECK(nearf(land.look_at().x, 600.0f, 1.0f));

        // End (ease_reset) eases orientation/zoom to defaults while keeping pivot
        land.rotate(35.0f, -15.0f);
        land.ease_reset();
        settle(land);
        CHECK(nearf(land.yaw_deg(), 0.0f, 0.5f) && nearf(land.distance(), 460.0f, 1.0f) &&
              nearf(land.look_at().x, 600.0f, 1.0f));

        // Home (ease_home) eases orientation/zoom AND pivot to home
        land.ease_home();
        settle(land);
        CHECK(nearf(land.look_at().x, 100.0f, 1.0f) && nearf(land.look_at().y, -200.0f, 1.0f));
    }

    // 4. 3D bounding sphere framing across aspect ratios + smooth follow release on pan / Home / SavedCamera restore
    {
        const FocusUnit fleet[] = {
            {{100.0f, 200.0f, 80.0f}, 40.0f},
            {{300.0f, 200.0f, 160.0f}, 50.0f},
        };
        const BoundingSphere s = selection_bounding_sphere(fleet);
        CHECK(s.valid() && nearf(s.center.x, 205.0f, 1.0f) && nearf(s.center.y, 200.0f, 1.0f) && nearf(s.center.z, 125.0f, 1.0f));
        const float d_16_9 = frame_sphere_distance(s.radius, tactical_fov_x(55.0f, 16.0f / 9.0f), 16.0f / 9.0f, 200.0f, 2900.0f);
        const float d_4_3 = frame_sphere_distance(s.radius, tactical_fov_x(55.0f, 4.0f / 3.0f), 4.0f / 3.0f, 200.0f, 2900.0f);
        const float d_wide = frame_sphere_distance(s.radius, tactical_fov_x(55.0f, 21.0f / 9.0f), 21.0f / 9.0f, 200.0f, 2900.0f);
        CHECK(d_wide > d_16_9 && d_16_9 > 200.0f && d_4_3 > 200.0f);  // narrower vertical FOV on wider aspect requires greater distance

        TacticalCameraController sp(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        sp.set_bounds({-5000, -5000, 5000, 5000});
        sp.start_follow(s.center, d_16_9);
        CHECK(sp.following());
        settle(sp);
        CHECK(nearf(sp.look_at().x, s.center.x, 1.0f) && nearf(sp.look_at().z, s.center.z, 1.0f));
        CHECK(nearf(sp.distance(), d_16_9, 1.0f));

        // Orbiting and zooming while following keeps follow active!
        sp.rotate(30.0f, -10.0f);
        sp.zoom(2.0f);
        sp.update_follow_target({400.0f, 350.0f, 140.0f});
        settle(sp);
        CHECK(sp.following() && nearf(sp.look_at().x, 400.0f, 1.0f) && nearf(sp.look_at().z, 140.0f, 1.0f));

        // WASD deliberate pan immediately releases follow
        InputState in;
        FrameDriver drv(1280, 720);
        drv.step(1.0f / 60.0f);
        drv.key('W', true);
        in.update(drv.f);
        sp.update(in, keys, drv.f.dt);
        CHECK(!sp.following());

        // clear_transient_state (called by SavedCamera::restore) clears follow, drag, easing
        sp.start_follow({500, 500, 50});
        CHECK(sp.following());
        sp.clear_transient_state();
        CHECK(!sp.following() && sp.drag() == TacticalCameraController::Drag::None);
    }

    // 5. TKL roll defaults ([ / ] with exact-modifier None, avoiding Shift+[ and Alt+[/], yielding to player bindings);
    // Tactical 360 only (#1179): Current Controls keeps the retail binding set.
    {
        HotkeyTable ht;
        Bindings cur;
        ht.apply_to_bindings(cur);  // Current Controls (the default)
        CHECK(cur.binding(Action::RollLeft, 0) == (KeyBinding{vk::kNumpad4, kModNone}) && cur.binding(Action::RollLeft, 1).key == 0);
        CHECK(cur.binding(Action::RollRight, 0) == (KeyBinding{vk::kNumpad6, kModNone}) && cur.binding(Action::RollRight, 1).key == 0);
        CHECK(Bindings{}.binding(Action::RollLeft, 1).key == 0 && Bindings{}.binding(Action::RollRight, 1).key == 0);

        Bindings b;
        ht.apply_to_bindings(b, TacticalCameraMode::Tactical360);
        CHECK(b.binding(Action::RollLeft, 0) == (KeyBinding{vk::kNumpad4, kModNone}));
        CHECK(b.binding(Action::RollLeft, 1) == (KeyBinding{vk::kOem4, kModNone}));
        CHECK(b.binding(Action::RollRight, 0) == (KeyBinding{vk::kNumpad6, kModNone}));
        CHECK(b.binding(Action::RollRight, 1) == (KeyBinding{vk::kOem6, kModNone}));

        // Verify unmodified [ rolls left, while Shift+[ and Alt+[ do NOT roll left
        InputState in;
        FrameDriver drv;
        drv.step(1.0f / 60.0f);
        drv.key(vk::kOem4, true);
        in.update(drv.f);
        CHECK(b.held(in, Action::RollLeft));

        drv.step(1.0f / 60.0f);
        drv.key(vk::kShift, true);
        in.update(drv.f);
        CHECK(!b.held(in, Action::RollLeft));  // Shift+[ is Ability_SpaceSelfDestruct

        drv.step(1.0f / 60.0f);
        drv.key(vk::kShift, false);
        drv.key(vk::kAlt, true);
        in.update(drv.f);
        CHECK(!b.held(in, Action::RollLeft));  // Alt+[ is Ability_WeakenEnemy

        // Explicit player rebinding takes precedence over TKL default
        HotkeyTable custom;
        custom.bind(hk::kRollLeft, {'J', HotkeyMod::None});
        Bindings cb;
        custom.apply_to_bindings(cb, TacticalCameraMode::Tactical360);
        CHECK(cb.binding(Action::RollLeft, 0) == (KeyBinding{'J', kModNone}) && cb.binding(Action::RollLeft, 1).key == 0);
    }

    // 5b. Saved-profile migration (#1179): an older profile without the port's camera slots, and one where the player
    // put unmodified [ on another hotkey. The player's binding wins, switching modes leaves the table alone, and a save
    // after either mode writes the same profile (the [ / ] roll keys never enter it).
    {
        auto profile_of = [](const HotkeyTable& t) {
            HotkeyProfile p;
            t.save(p);
            return p;
        };
        // an original-format profile: only the retail slots
        HotkeyProfile old_prof = profile_of(HotkeyTable{});
        old_prof["KeySettingsCount"] = static_cast<int32_t>(kOriginalHotkeySlots);
        for (uint16_t i = kOriginalHotkeySlots; i < kHotkeySlots; ++i) {
            old_prof.erase("KeySettingKeycode" + std::to_string(i));
            old_prof.erase("KeySettingModifier" + std::to_string(i));
        }
        HotkeyTable old_t;
        CHECK(old_t.load(old_prof));
        Bindings ob;
        old_t.apply_to_bindings(ob);
        CHECK(ob.binding(Action::RollLeft, 1).key == 0 && ob.binding(Action::RollRight, 1).key == 0);
        old_t.apply_to_bindings(ob, TacticalCameraMode::Tactical360);
        CHECK(ob.binding(Action::RollLeft, 1) == (KeyBinding{vk::kOem4, kModNone}));
        CHECK(ob.binding(Action::RollRight, 1) == (KeyBinding{vk::kOem6, kModNone}));
        CHECK(profile_of(old_t) == profile_of(HotkeyTable{}));  // nothing lost or added on save

        // the player bound unmodified [ to another hotkey (slot 20) in an older profile
        HotkeyProfile mine = old_prof;
        mine["KeySettingKeycode20"] = vk::kOem4;
        mine["KeySettingModifier20"] = 0;
        HotkeyTable mine_t;
        CHECK(mine_t.load(mine));
        const HotkeyProfile before = profile_of(mine_t);
        Bindings mb;
        mine_t.apply_to_bindings(mb, TacticalCameraMode::Tactical360);
        CHECK(mb.binding(Action::RollLeft, 1).key == 0);                            // [ stays the player's
        CHECK(mb.binding(Action::RollRight, 1) == (KeyBinding{vk::kOem6, kModNone}));  // ] is still free
        CHECK(mine_t.binding(20) == (HotkeyBinding{vk::kOem4, HotkeyMod::None}));
        mine_t.apply_to_bindings(mb);  // switch back to Current Controls
        CHECK(mb.binding(Action::RollLeft, 1).key == 0 && mb.binding(Action::RollRight, 1).key == 0);
        mine_t.apply_to_bindings(mb, TacticalCameraMode::Tactical360);  // and to Tactical 360 again
        CHECK(profile_of(mine_t) == before);
        HotkeyTable reloaded;
        CHECK(reloaded.load(profile_of(mine_t)));
        CHECK(reloaded.binding(20) == (HotkeyBinding{vk::kOem4, HotkeyMod::None}));
    }
}

// ---- Step 4: LMB + RMB chord orbit, ChordDraining, zero-leak order emission & previews ----
void test_chord_orbit_and_draining() {
    const Bindings keys;
    tactical::TreeSet trees(2);
    trees.add(101, {{-20, -20, -20}, {20, 20, 20}}, 1, {0});
    trees.add(202, {{200, 200, -20}, {240, 240, 20}}, 1, {1});

    TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning(true));
    cam.set_bounds({-5000, -5000, 5000, 5000});

    InputRouter router;
    InputState in;
    OrderTranslator orders;
    orders.set_selection({101});

    bool hud_hit_active = false;
    bool targeting_active = false;
    RouteHooks hooks;
    hooks.chord_orbit_enabled = true;
    hooks.hud_hit = [&](int32_t, int32_t) { return hud_hit_active ? 5 : -1; };
    hooks.targeting_active = [&] { return targeting_active; };
    hooks.chord_first_eligible = [&](Button b) { return !in.button(b).in_double_press; };

    FrameDriver drv(1280, 720);
    RoutedInput routed;

    auto tick = [&]() -> std::vector<UiOrder> {
        router.route(drv.f, hooks, routed);
        in.update(routed.world);
        cam.update(in, keys, drv.f.dt);
        OrderContext ctx;
        ctx.mode = UiMode::Space;
        ctx.local_player = 0;
        ctx.view = make_view(cam.params(16.0f / 9.0f), 1280, 720);
        ctx.trees = &trees;
        orders.update(in, keys, ctx);
        return orders.take_orders();
    };

    // Neutral initial frame
    drv.step(1.0f / 60.0f);
    CHECK(tick().empty());

    // 1. Press order 1: LMB down (starts drag-select), then RMB down -> promotes to OrbitActive, cancels box, zero leak!
    drv.step(1.0f / 60.0f);
    drv.move(300, 300);
    drv.down(Button::Left);
    CHECK(tick().empty());
    drv.step(1.0f / 60.0f);
    drv.move(340, 340);  // dragging LMB box
    CHECK(tick().empty());
    CHECK(in.button(Button::Left).dragging);

    drv.step(1.0f / 60.0f);
    drv.down(Button::Right);  // promote!
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::OrbitActive && routed.chord_just_promoted && routed.chord_cancelled_world);
    CHECK(!in.button(Button::Left).dragging && !in.button(Button::Left).drag_ended && !in.button(Button::Left).click);
    CHECK(cam.drag() == TacticalCameraController::Drag::Rotate && cam.wants_cursor_lock());

    // Orbit drag moves camera cleanly
    const float yaw0 = cam.yaw_deg();
    drv.step(1.0f / 60.0f);
    drv.raw_delta(100, -40);
    CHECK(tick().empty());
    CHECK(std::fabs(cam.yaw_deg() - yaw0) > 5.0f);

    // Release order 1: release LMB first -> ChordDraining (RMB still held), zero leak
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::ChordDraining && !cam.wants_cursor_lock());

    // Re-press LMB during ChordDraining -> STILL consumed cleanly, zero leak!
    drv.step(1.0f / 60.0f);
    drv.down(Button::Left);
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::ChordDraining);
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::ChordDraining);

    // Finally release RMB -> returns to Idle with zero leaked orders or clicks!
    drv.step(1.0f / 60.0f);
    drv.up(Button::Right);
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::Idle && !in.button(Button::Right).click && !in.button(Button::Left).click);

    // 2. Press order 2: RMB down (move_aim preview active), then LMB down -> promotes, cancels move_aim, release RMB first!
    drv.step(1.0f / 60.0f);
    drv.move(500, 400);
    drv.down(Button::Right);
    CHECK(tick().empty());
    {
        OrderContext ctx;
        ctx.mode = UiMode::Space;
        ctx.local_player = 0;
        ctx.view = make_view(cam.params(16.0f / 9.0f), 1280, 720);
        ctx.trees = &trees;
        CHECK(orders.move_aim(in, ctx).has_value());  // pending right-drag move aim
    }
    drv.step(1.0f / 60.0f);
    drv.down(Button::Left);  // promote!
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::OrbitActive);
    {
        OrderContext ctx;
        ctx.mode = UiMode::Space;
        ctx.local_player = 0;
        ctx.view = make_view(cam.params(16.0f / 9.0f), 1280, 720);
        ctx.trees = &trees;
        CHECK(!orders.move_aim(in, ctx).has_value());  // fleet-group / facing preview cancelled!
    }
    // Alt + LMB + RMB drives analog roll
    drv.step(1.0f / 60.0f);
    drv.key(vk::kAlt, true);
    drv.raw_delta(120, 0);
    CHECK(tick().empty());
    CHECK(cam.drag() == TacticalCameraController::Drag::Roll);
    drv.step(1.0f / 60.0f);
    drv.key(vk::kAlt, false);
    drv.up(Button::Right);  // release RMB first
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::ChordDraining);
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);  // release LMB -> Idle
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::Idle);

    // 3. Same-frame LMB + RMB press and same-frame release -> zero leak
    drv.step(1.0f / 60.0f);
    drv.down(Button::Left);
    drv.down(Button::Right);
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::OrbitActive);
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);
    drv.up(Button::Right);
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::Idle);

    // 4. Next ordinary RMB click on open ground emits a normal MoveToRay order cleanly!
    drv.step(1.0f / 60.0f);
    drv.move(480, 460);
    drv.down(Button::Right);
    CHECK(tick().empty());
    drv.step(1.0f / 60.0f);
    drv.up(Button::Right);
    const std::vector<UiOrder> move_orders = tick();
    CHECK(move_orders.size() == 1 && move_orders[0].event.type() == commands::EventType::MoveToRay);

    // 5. Committed double-press move order: pressing LMB while in_double_press does NOT hijack!
    drv.step(0.1f);  // within 0.5s double-click window at same spot (480, 460)
    drv.down(Button::Right);
    const std::vector<UiOrder> dbl_orders = tick();
    CHECK(dbl_orders.size() == 1 && in.button(Button::Right).in_double_press);
    drv.step(1.0f / 60.0f);
    drv.down(Button::Left);
    (void)tick();
    CHECK(routed.chord_phase == ChordPhase::Idle);  // NOT promoted because RMB already committed!
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);
    drv.up(Button::Right);
    (void)tick();

    // 6. HUD / Targeting ownership prevents chord promotion
    hud_hit_active = true;
    drv.step(0.6f);
    drv.down(Button::Left);  // owned by HUD
    (void)tick();
    CHECK(router.owner(Button::Left) == PointerTarget::Hud);
    hud_hit_active = false;
    drv.step(1.0f / 60.0f);
    drv.down(Button::Right);  // world press while LMB owned by HUD -> no chord!
    (void)tick();
    CHECK(routed.chord_phase == ChordPhase::Idle);
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);
    drv.up(Button::Right);
    (void)tick();

    targeting_active = true;
    drv.step(0.6f);
    drv.down(Button::Left);
    drv.down(Button::Right);
    (void)tick();
    CHECK(routed.chord_phase == ChordPhase::Idle);
    targeting_active = false;
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);
    drv.up(Button::Right);
    (void)tick();

    // 7. Chord orbit during click-to-place pick (e.g. reinforcements): orbiting suppresses both LMB and RMB clicks
    //    (zero accidental drop, zero accidental cancel), and the next plain LMB click fires cleanly.
    drv.step(0.6f);
    CHECK(!in.button(Button::Right).in_double_press);  // cleared cleanly when idle
    drv.move(520, 420);
    drv.down(Button::Left);
    (void)tick();
    CHECK(!in.button(Button::Left).click && !in.button(Button::Right).click);
    drv.step(1.0f / 60.0f);
    drv.down(Button::Right);
    (void)tick();
    CHECK(routed.chord_phase == ChordPhase::OrbitActive);
    CHECK(!in.button(Button::Left).click && !in.button(Button::Right).click);
    const float yaw_pick = cam.yaw_deg();
    drv.step(1.0f / 60.0f);
    drv.raw_delta(90, -20);
    (void)tick();
    CHECK(std::fabs(cam.yaw_deg() - yaw_pick) > 3.0f);
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);
    drv.up(Button::Right);
    (void)tick();
    CHECK(routed.chord_phase == ChordPhase::Idle && !in.button(Button::Left).click && !in.button(Button::Right).click);
    // Subsequent plain LMB click emits a normal click (e.g. drops the reinforcement)
    drv.step(1.0f / 60.0f);
    drv.down(Button::Left);
    (void)tick();
    drv.step(1.0f / 60.0f);
    drv.up(Button::Left);
    (void)tick();
    CHECK(in.button(Button::Left).click);

    // 8. Chord promotion over a selected own unit emits zero RMB click (never opens sell button or ability palette),
    //    and cancel_drag() drops cursor lock on pause while preserving selection follow.
    drv.step(0.6f);
    drv.move(640, 360);  // directly over own selected unit 101 at origin
    drv.down(Button::Right);
    (void)tick();
    drv.step(1.0f / 60.0f);
    drv.down(Button::Left);  // promote before RMB release -> suppresses sell / ability palette click!
    CHECK(tick().empty());
    CHECK(routed.chord_phase == ChordPhase::OrbitActive && !in.button(Button::Right).click);
    cam.start_follow({0.0f, 0.0f, 0.0f});
    CHECK(cam.following() && cam.wants_cursor_lock());
    cam.cancel_drag();
    CHECK(cam.following() && !cam.wants_cursor_lock());  // pause releases cursor lock without breaking follow!
    drv.step(1.0f / 60.0f);
    drv.up(Button::Right);
    drv.up(Button::Left);
    CHECK(tick().empty());
    CHECK(!in.button(Button::Right).click && routed.chord_phase == ChordPhase::Idle);

    // 9. Focus loss resets router & camera transient state cleanly
    drv.step(0.6f);
    drv.down(Button::Left);
    drv.down(Button::Right);
    (void)tick();
    CHECK(routed.chord_phase == ChordPhase::OrbitActive);
    router.reset();
    cam.clear_transient_state();
    CHECK(router.chord_phase() == ChordPhase::Idle && !cam.wants_cursor_lock() && !cam.following());
}

// ---- Pointer-anchored wheel zoom-in, follow zoom preservation, and Camera & Controls dialog mode toggle ----
void test_pointer_zoom_and_camera_dialog() {
    const Bindings keys;

    // 1. Wheel zoom-in anchors the ground point under the cursor; wheel zoom while following keeps follow active
    {
        TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, tactical360_tuning());
        cam.set_bounds({-5000, -5000, 5000, 5000});
        cam.set_look_at({0, 0, 0});
        cam.set_distance(1200.0f);

        const int32_t px = 900, py = 260;
        const View v0 = make_view(cam.params(16.0f / 9.0f), 1280, 720);
        Vec3 world0{};
        CHECK(ray_plane_z(pixel_ray(v0, px, py), 0.0f, world0));

        FrameDriver drv(1280, 720);
        InputState in;
        drv.step(1.0f / 60.0f);
        drv.move(px, py);
        drv.f.wheel = 3.0f;  // zoom in toward pointer
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        for (int i = 0; i < 60; ++i) {
            drv.step(1.0f / 60.0f);
            in.update(drv.f);
            cam.update(in, keys, drv.f.dt);
        }
        CHECK(cam.distance() < 1000.0f);
        CHECK(std::hypot(cam.look_at().x, cam.look_at().y) > 20.0f);  // pivot shifted toward pointer
        const View v1 = make_view(cam.params(16.0f / 9.0f), 1280, 720);
        Vec3 world1{};
        CHECK(ray_plane_z(pixel_ray(v1, px, py), 0.0f, world1));
        CHECK(std::hypot(world1.x - world0.x, world1.y - world0.y) < 3.0f);  // anchored under cursor!

        // Zoom while following: stays in follow mode and zooms around followed target, NOT cursor
        cam.start_follow({500.0f, -300.0f, 0.0f});
        settle(cam);
        drv.step(1.0f / 60.0f);
        drv.move(200, 150);
        drv.f.wheel = 2.0f;
        in.update(drv.f);
        cam.update(in, keys, drv.f.dt);
        for (int i = 0; i < 60; ++i) {
            drv.step(1.0f / 60.0f);
            in.update(drv.f);
            cam.update(in, keys, drv.f.dt);
        }
        CHECK(cam.following());
        CHECK(nearf(cam.look_at().x, 500.0f, 1.0f) && nearf(cam.look_at().y, -300.0f, 1.0f));
    }

    // 2. Rollout defaults & mode switching preserve saved key bindings
    {
        CameraSettings settings;
        CHECK(settings.tactical_camera_mode == TacticalCameraMode::CurrentControls && settings.chord_orbit);  // #1183 / #1181

        HotkeyTable hk_table;
        hk_table.bind(hk::kRollLeft, {'J', HotkeyMod::None});
        HotkeyProfile saved_before;
        hk_table.save(saved_before);

        TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, CameraTuning{});
        cam.set_tuning(tactical360_tuning(true));
        CHECK(cam.tactical360());
        cam.set_tuning(CameraTuning{});
        CHECK(!cam.tactical360());

        HotkeyProfile saved_after;
        hk_table.save(saved_after);
        CHECK(saved_after == saved_before);
    }
}

// #1185 Classic Retail: Current Controls with the original's clamps and binding set. The retail-derived behaviours
// (wheel zoom steps, Insert overview levels, End, Home, edge scroll speed, the land pitch spline) are the ones
// test_ui.cpp checks against docs/re for Current Controls; here Classic Retail must give exactly the same results.
void test_classic_retail() {
    CameraTuning classic;
    classic.mode = TacticalCameraMode::ClassicRetail;
    classic = mode_tuning(classic);
    CHECK(!classic.free_rotation && mode_tuning(CameraTuning{}).free_rotation && mode_tuning(tactical360_tuning()).free_rotation);

    // Rotation: yaw / pitch clamped to the data (Yaw_ / Pitch_Min / Max), no roll; Current Controls rotates freely.
    {
        TacticalCameraController cl(space_mode_defaults(), UiConstants{}.tactical, classic);
        TacticalCameraController cur(space_mode_defaults(), UiConstants{}.tactical, mode_tuning(CameraTuning{}));
        CHECK(!cl.tactical360());
        for (TacticalCameraController* c : {&cl, &cur}) {
            c->rotate(0.0f, 200.0f);
            c->roll(30.0f);
        }
        const TacticalCameraConstants sp = space_mode_defaults();
        CHECK(cl.pitch_deg() <= sp.pitch_max + 1e-3f && cl.pitch_deg() >= sp.pitch_min - 1e-3f && nearf(cl.roll_deg(), 0.0f));
        CHECK(cur.pitch_deg() > sp.pitch_max + 1.0f || !nearf(cur.roll_deg(), 0.0f));
        cl.rotate(0.0f, -400.0f);
        CHECK(nearf(cl.pitch_deg(), sp.pitch_min, 1e-2f));
    }

    // Bindings: the scroll keys on the arrows, no keyboard yaw / pitch / roll / zoom; a rebound scroll key is kept.
    {
        HotkeyTable ht;
        Bindings b;
        ht.apply_to_bindings(b, TacticalCameraMode::ClassicRetail);
        CHECK(b.binding(Action::ScrollUp, 0) == (KeyBinding{vk::kUp, kModAny}));
        CHECK(b.binding(Action::ScrollDown, 0) == (KeyBinding{vk::kDown, kModAny}));
        CHECK(b.binding(Action::ScrollLeft, 0) == (KeyBinding{vk::kLeft, kModAny}));
        CHECK(b.binding(Action::ScrollRight, 0) == (KeyBinding{vk::kRight, kModAny}));
        for (const Action a : {Action::RotateLeft, Action::RotateRight, Action::PitchUp, Action::PitchDown, Action::RollLeft,
                               Action::RollRight, Action::ZoomIn, Action::ZoomOut})
            CHECK(b.binding(a, 0).key == 0 && b.binding(a, 1).key == 0);
        CHECK(b.binding(Action::ResetCamera, 0).key == vk::kEnd);
        ht.bind(hk::kScrollUp, {'I', HotkeyMod::None});
        ht.apply_to_bindings(b, TacticalCameraMode::ClassicRetail);
        CHECK(b.binding(Action::ScrollUp, 0).key == 'I' && b.binding(Action::ScrollDown, 0).key == vk::kDown);
        Bindings cur;
        HotkeyTable{}.apply_to_bindings(cur);  // Current Controls keeps the port's W A S D and camera keys
        CHECK(cur.binding(Action::ScrollUp, 0).key == 'W' && cur.binding(Action::RotateLeft, 0).key == vk::kLeft);
    }

    // Zoom steps, Insert overview levels, End, Home, edge scroll, the land spline: the same as Current Controls.
    for (bool land : {false, true}) {
        const TacticalCameraConstants cc = land ? land_mode_defaults() : space_mode_defaults();
        TacticalCameraController cl(cc, UiConstants{}.tactical, classic);
        TacticalCameraController cur(cc, UiConstants{}.tactical, mode_tuning(CameraTuning{}));
        Bindings keys_cl, keys_cur;
        HotkeyTable{}.apply_to_bindings(keys_cl, TacticalCameraMode::ClassicRetail);
        HotkeyTable{}.apply_to_bindings(keys_cur);
        const auto same = [&](const char* what) {
            const Vec3 a = cl.look_at(), b = cur.look_at();
            const bool ok = nearf(a.x, b.x, 1e-2f) && nearf(a.y, b.y, 1e-2f) && nearf(cl.distance(), cur.distance(), 1e-2f) &&
                            nearf(cl.pitch_deg(), cur.pitch_deg(), 1e-2f) && nearf(cl.yaw_deg(), cur.yaw_deg(), 1e-2f) &&
                            cl.overview_level() == cur.overview_level() && cl.overview_changes() == cur.overview_changes();
            if (!ok) std::printf("  classic retail differs from Current Controls after %s (land %d)\n", what, land ? 1 : 0);
            CHECK(ok);
        };
        for (TacticalCameraController* c : {&cl, &cur}) {
            c->set_bounds({-4000, -4000, 4000, 4000});
            c->set_home({250.0f, -120.0f, 0.0f});
            c->set_look_at({600.0f, 400.0f, 0.0f});
        }
        same("setup");
        for (float n : {1.0f, 1.0f, -3.0f, 2.0f}) {
            for (TacticalCameraController* c : {&cl, &cur}) {
                c->zoom(n);
                settle(*c);
            }
            same("a wheel zoom");
        }
        for (int i = 0; i < 3; ++i) {
            for (TacticalCameraController* c : {&cl, &cur}) {
                c->toggle_overview();
                settle(*c);
            }
            same("Insert");
        }
        for (TacticalCameraController* c : {&cl, &cur}) {
            c->rotate(20.0f, 0.0f);
            c->reset();
            settle(*c);
        }
        same("End");
        for (TacticalCameraController* c : {&cl, &cur}) {
            c->home();
            settle(*c);
        }
        same("Home");
        // Edge scroll: the pointer on the right edge for half a second (the fullscreen speed, §2).
        InputState in_cl, in_cur;
        FrameDriver drv(1280, 720);
        const float x0 = cl.look_at().x;
        for (int i = 0; i < 30; ++i) {
            drv.step(1.0f / 60.0f);
            drv.move(1279, 360);
            in_cl.update(drv.f);
            in_cur.update(drv.f);
            cl.update(in_cl, keys_cl, drv.f.dt);
            cur.update(in_cur, keys_cur, drv.f.dt);
        }
        CHECK(cl.look_at().x > x0 + 1.0f);  // it scrolled
        same("an edge scroll");
    }
}

// #1544: configurable gameplay & camera bindings across modes (LevelHorizon, FocusSelection, Fighter/Bomber Wing,
// ClassicRetail explicit rebinds, profile migration & defaults).
void test_configurable_bindings() {
    // 1. New slots & defaults
    CHECK(hotkey_slot("CameraLevelHorizon") == hk::kCameraLevelHorizon &&
          hotkey_slot("CameraFocusSelection") == hk::kCameraFocusSelection &&
          hotkey_slot("SelectFighterWing") == hk::kSelectFighterWing &&
          hotkey_slot("SelectBomberWing") == hk::kSelectBomberWing);
    {
        HotkeyTable def;
        CHECK(def.binding(hk::kCameraLevelHorizon) == (HotkeyBinding{vk::kOem5, HotkeyMod::None}));
        CHECK(def.binding(hk::kCameraFocusSelection) == (HotkeyBinding{vk::kSpace, HotkeyMod::Ctrl}));
        CHECK(def.binding(hk::kSelectFighterWing) == (HotkeyBinding{0x71, HotkeyMod::None}));
        CHECK(def.binding(hk::kSelectBomberWing) == (HotkeyBinding{0x72, HotkeyMod::None}));
    }

    // 2. LevelHorizon rebinding in Tactical 360 and Current Controls: new key works, old keys (\ and Numpad 5) stop.
    for (TacticalCameraMode mode : {TacticalCameraMode::Tactical360, TacticalCameraMode::CurrentControls}) {
        HotkeyTable ht;
        Bindings b;
        ht.apply_to_bindings(b, mode);
        CHECK(b.binding(Action::LevelHorizon, 0) == (KeyBinding{vk::kOem5, kModNone}));
        if (mode == TacticalCameraMode::Tactical360)
            CHECK(b.binding(Action::LevelHorizon, 1) == (KeyBinding{vk::kNumpad5, kModNone}));
        else
            CHECK(b.binding(Action::LevelHorizon, 1).key == 0);

        auto make_rolled = [&]() {
            CameraTuning t;
            t.mode = mode;
            TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, mode_tuning(t));
            cam.set_bounds({-4000, -4000, 4000, 4000});
            cam.roll(35.0f);
            CHECK(std::fabs(cam.roll_deg()) > 20.0f);
            return cam;
        };

        // Default \ levels the horizon
        {
            TacticalCameraController cam = make_rolled();
            InputState in;
            FrameDriver drv;
            drv.step(1.0f / 60.0f);
            drv.key(vk::kOem5, true);
            in.update(drv.f);
            cam.update(in, b, drv.f.dt);
            drv.step(1.0f / 60.0f);
            drv.key(vk::kOem5, false);
            in.update(drv.f);
            for (int i = 0; i < 60; ++i) {
                drv.step(1.0f / 60.0f);
                in.update(drv.f);
                cam.update(in, b, drv.f.dt);
            }
            CHECK(std::fabs(cam.roll_deg()) < 1.0f);
        }

        // Rebind LevelHorizon to 'B': 'B' levels, \ and Numpad 5 do NOT.
        ht.bind(hk::kCameraLevelHorizon, {'B', HotkeyMod::None});
        ht.apply_to_bindings(b, mode);
        CHECK(b.binding(Action::LevelHorizon, 0) == (KeyBinding{'B', kModNone}) && b.binding(Action::LevelHorizon, 1).key == 0);
        {
            TacticalCameraController cam = make_rolled();
            const float rolled = cam.roll_deg();
            InputState in;
            FrameDriver drv;
            for (uint16_t old_k : {vk::kOem5, vk::kNumpad5}) {
                drv.step(1.0f / 60.0f);
                drv.key(old_k, true);
                in.update(drv.f);
                cam.update(in, b, drv.f.dt);
                drv.step(1.0f / 60.0f);
                drv.key(old_k, false);
                in.update(drv.f);
                cam.update(in, b, drv.f.dt);
            }
            CHECK(nearf(cam.roll_deg(), rolled, 1.0f));  // old keys no longer level

            drv.step(1.0f / 60.0f);
            drv.key('B', true);
            in.update(drv.f);
            cam.update(in, b, drv.f.dt);
            drv.step(1.0f / 60.0f);
            drv.key('B', false);
            in.update(drv.f);
            for (int i = 0; i < 60; ++i) {
                drv.step(1.0f / 60.0f);
                in.update(drv.f);
                cam.update(in, b, drv.f.dt);
            }
            CHECK(std::fabs(cam.roll_deg()) < 1.0f);  // new key levels
        }
    }

    // 3. Rebind RollLeft to 'J': 'J' rolls in CurrentControls and Tactical360; Numpad 4 and [ stop rolling.
    for (TacticalCameraMode mode : {TacticalCameraMode::CurrentControls, TacticalCameraMode::Tactical360}) {
        HotkeyTable ht;
        ht.bind(hk::kRollLeft, {'J', HotkeyMod::None});
        Bindings b;
        ht.apply_to_bindings(b, mode);
        CameraTuning t;
        t.mode = mode;
        TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, mode_tuning(t));
        cam.set_bounds({-4000, -4000, 4000, 4000});
        InputState in;
        FrameDriver drv;
        for (uint16_t old_k : {vk::kNumpad4, vk::kOem4}) {
            drv.step(1.0f / 60.0f);
            drv.key(old_k, true);
            in.update(drv.f);
            cam.update(in, b, drv.f.dt);
            drv.step(1.0f / 60.0f);
            drv.key(old_k, false);
            in.update(drv.f);
            cam.update(in, b, drv.f.dt);
        }
        CHECK(nearf(cam.roll_deg(), 0.0f, 1e-2f));
        for (int i = 0; i < 10; ++i) {
            drv.step(1.0f / 60.0f);
            drv.key('J', true);
            in.update(drv.f);
            cam.update(in, b, drv.f.dt);
        }
        CHECK(std::fabs(cam.roll_deg()) > 1.0f);
    }

    // 4. ClassicRetail honors explicit player rebinds for yaw and zoom while keeping defaults off.
    {
        HotkeyTable ht;
        ht.bind(hk::kYawLeft, {'J', HotkeyMod::None});
        ht.bind(hk::kZoomIn, {'K', HotkeyMod::None});
        Bindings b;
        ht.apply_to_bindings(b, TacticalCameraMode::ClassicRetail);
        CHECK(b.binding(Action::RotateLeft, 0) == (KeyBinding{'J', kModNone}));
        CHECK(b.binding(Action::RotateRight, 0).key == 0);  // still at default -> off in ClassicRetail
        CHECK(b.binding(Action::ZoomIn, 0) == (KeyBinding{'K', kModNone}));
        CHECK(b.binding(Action::ZoomOut, 0).key == 0);     // still at default -> off in ClassicRetail

        CameraTuning t;
        t.mode = TacticalCameraMode::ClassicRetail;
        TacticalCameraController cam(space_mode_defaults(), UiConstants{}.tactical, mode_tuning(t));
        cam.set_bounds({-4000, -4000, 4000, 4000});
        const float yaw0 = cam.yaw_deg(), d0 = cam.distance();
        InputState in;
        FrameDriver drv;
        for (int i = 0; i < 15; ++i) {
            drv.step(1.0f / 60.0f);
            drv.key('J', true);
            drv.key('K', true);
            in.update(drv.f);
            cam.update(in, b, drv.f.dt);
        }
        CHECK(std::fabs(cam.yaw_deg() - yaw0) > 1.0f && cam.distance() < d0 - 1.0f);
    }

    // 5. Profile round-trip, 168-slot legacy migration (no collision shadowing), and reset_defaults().
    {
        HotkeyTable ht;
        ht.bind(hk::kCameraLevelHorizon, {'B', HotkeyMod::None});
        ht.bind(hk::kSelectFighterWing, {0x73, HotkeyMod::None});  // F4
        HotkeyProfile prof;
        ht.save(prof);
        HotkeyTable reloaded;
        CHECK(reloaded.load(prof));
        CHECK(reloaded.binding(hk::kCameraLevelHorizon) == (HotkeyBinding{'B', HotkeyMod::None}));
        CHECK(reloaded.binding(hk::kSelectFighterWing) == (HotkeyBinding{0x73, HotkeyMod::None}));
        reloaded.reset_defaults();
        CHECK(reloaded.binding(hk::kCameraLevelHorizon) == (HotkeyBinding{vk::kOem5, HotkeyMod::None}));
        CHECK(reloaded.binding(hk::kSelectFighterWing) == (HotkeyBinding{0x71, HotkeyMod::None}));

        // Legacy 168-slot profile where slot 20 (Reinforce) already uses F2: SelectFighterWing is unbound, not shadowing.
        HotkeyTable old_custom;
        old_custom.bind(hk::kReinforce, {0x71, HotkeyMod::None});
        HotkeyProfile legacy;
        old_custom.save(legacy);
        legacy["KeySettingsCount"] = 168;
        for (uint16_t s = 168; s < kHotkeySlots; ++s) {
            legacy.erase("KeySettingKeycode" + std::to_string(s));
            legacy.erase("KeySettingModifier" + std::to_string(s));
        }
        HotkeyTable migrated;
        CHECK(migrated.load(legacy));
        CHECK(migrated.binding(hk::kReinforce) == (HotkeyBinding{0x71, HotkeyMod::None}));
        CHECK(migrated.binding(hk::kSelectFighterWing).key == -1);
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_ui_camera_rework_tests") {
    test_space_pan_response();
    test_space_fov_override();
    test_space_zoom_transition();
    test_overview_cut();
    test_tactical360_overview_jump();
    test_tactical360_overview_over_hills();
    test_current_controls_baseline();
    test_tactical360_pose_and_pan();
    test_tactical360_zoom_focus_and_scripts();
    test_chord_orbit_and_draining();
    test_pointer_zoom_and_camera_dialog();
    test_classic_retail();
    test_configurable_bindings();
    if (g_fail) {
        std::printf("alamo_ui_camera_rework_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_ui_camera_rework_tests: all passed\n");
    return 0;
}
