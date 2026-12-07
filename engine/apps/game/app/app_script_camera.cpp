// alamo_game App: the Tactical 360 camera playtest (ALAMO_SMOKE_CAMERA=1 with --smoke skirmish / land; #1181, #1182).
// The battle runs under Tactical 360 with LMB + RMB chord orbit on from its first tick, so every ordinary smoke step
// (selection, orders, queued orders, the ability pick, reinforcements, combat) runs under it too; then these steps drive
// the camera through the real input path (InputRouter, the HUD's ownership, the camera controller) like a player and
// check what a by-eye playtest would look for, as numbers, with PNGs of the poses:
//   orbit through the poles (space) / over terrain (land) with Ctrl + MMB: no steering reversal, no jump, the eye clear
//   of the ground; Alt + MMB roll then Backslash levels the horizon; MMB grab-pan keeps the grabbed point under the
//   pointer; wheel zoom to the overview and back without the FrameEffectAlpha cross-fade (Insert still cross-fades) and
//   with the overview level moving one way; the radar footprint of shallow, rolled, inverted and upward views; Ctrl +
//   Space follows the selection (the HUD stays: no Movie Mode) and a pan releases it; End keeps the pivot, Home goes to
//   the map's home; the chord in both press and release orders and re-pressed while draining emits no selection or
//   order, the next ordinary click, box selection, a same-type double click and a double-press move all work, and a
//   focus loss mid-orbit drops the cursor lock.
#include "app_script.hpp"
#include "game_app.hpp"

#include <cmath>

namespace alamo_game_app::script {
namespace {

using ui::Vec3;

constexpr float kRadToDeg = 57.29578f;

float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float len3(Vec3 a) { return std::sqrt(dot3(a, a)); }

ui::View cam_view(AppProbe& a) {
    return ui::make_view(a.battle_view().camera_params(a.width(), a.height()), a.width(), a.height());
}

void cam_fail(AppProbe& a, const std::string& what) {
    std::printf("script: camera playtest FAIL - %s\n", what.c_str());
    a.control().notes.push_back("camera playtest: " + what);
    a.control().smoke_ok = false;
}

const terrain::Terrain* land_terrain(AppProbe& a) {
    const render::MapScene* sc = a.battle_view().scene();
    return sc && !a.battle_view().space() ? &sc->map().terrain : nullptr;
}

// The terrain (land) or the pivot plane (space) under pixel (px, py): a march along the pick ray, then a bisection.
bool ground_hit(AppProbe& a, const ui::View& v, int32_t px, int32_t py, Vec3& hit) {
    const tactical::Ray r = ui::pixel_ray(v, px, py);
    const terrain::Terrain* t = land_terrain(a);
    if (!t) return ui::ray_plane_z(r, a.battle_camera().look_at().z, hit);
    auto at = [&](float s) { return Vec3{r.origin.x + r.dir.x * s, r.origin.y + r.dir.y * s, r.origin.z + r.dir.z * s}; };
    auto above = [&](float s) {
        const Vec3 p = at(s);
        return p.z > t->sample_height(p.x, p.y);
    };
    constexpr int kSteps = 4000;
    float lo = 0.0f;
    for (int i = 1; i <= kSteps; ++i) {
        const float s = static_cast<float>(i) / kSteps;
        if (above(s)) {
            lo = s;
            continue;
        }
        float hi = s;
        for (int k = 0; k < 30; ++k) {
            const float m = 0.5f * (lo + hi);
            (above(m) ? lo : hi) = m;
        }
        hit = at(0.5f * (lo + hi));
        return true;
    }
    return false;
}

// Rotates the camera's pitch with the controller (no input) until the view's forward has z == want (+- 0.02).
void pitch_forward_to(AppProbe& a, float want) {
    ui::TacticalCameraController& c = a.battle_camera();
    for (int i = 0; i < 400; ++i) {
        const float fz = cam_view(a).forward.z;
        if (std::fabs(fz - want) < 0.02f) return;
        c.rotate(0.0f, 1.0f);
        const float after = cam_view(a).forward.z;
        if (std::fabs(after - want) > std::fabs(fz - want)) {  // the wrong way: back, then the other way
            c.rotate(0.0f, -2.0f);
        }
    }
}

bool radar_ok(const ui::RadarFootprint& fp, std::string& why) {
    if (!fp.has_polygon) {
        const float hl = std::hypot(fp.heading.x, fp.heading.y);
        if (!std::isfinite(hl) || std::fabs(hl - 1.0f) > 0.05f) {
            why = "heading marker not a unit vector";
            return false;
        }
        return true;
    }
    if (fp.count < 3 || fp.count > fp.verts.size()) {
        why = std::to_string(fp.count) + " footprint vertices";
        return false;
    }
    double area = 0.0;
    for (uint32_t i = 0; i < fp.count; ++i) {
        const ui::Vec2f p = fp.verts[i], q = fp.verts[(i + 1) % fp.count];
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) {
            why = "a footprint vertex is not finite";
            return false;
        }
        area += static_cast<double>(p.x) * q.y - static_cast<double>(q.x) * p.y;
    }
    if (area <= 0.0) {
        why = "footprint winding not counter-clockwise (area " + std::to_string(area) + ")";
        return false;
    }
    return true;
}

// The selection's centre in the drawn frame (false: nothing selected that is drawn).
bool selection_centre(AppProbe& a, Vec3& c) {
    double x = 0, y = 0, z = 0;
    uint32_t n = 0;
    for (const render::SnapshotObject& o : a.battle_view().frame().objects)
        for (const uint32_t id : a.selection())
            if (static_cast<uint32_t>(o.id) == id) {
                x += o.position.x, y += o.position.y, z += o.position.z;
                ++n;
            }
    if (!n) return false;
    c = {static_cast<float>(x / n), static_cast<float>(y / n), static_cast<float>(z / n)};
    return true;
}

// The first local movable unit drawn on screen and its pixel (false: none).
bool local_unit_pixel(AppProbe& a, uint32_t& id, int32_t& px, int32_t& py) {
    const ui::View v = cam_view(a);
    for (const render::SnapshotObject& o : a.battle_view().frame().objects) {
        if (o.owner != a.local_player() || !a.unit_moves(o.id)) continue;
        float sx = 0, sy = 0;
        if (!ui::project(v, {o.position.x, o.position.y, o.position.z}, sx, sy)) continue;
        if (sx < 40 || sy < 40 || sx > static_cast<float>(a.width()) - 40 || sy > static_cast<float>(a.height()) * 0.7f) continue;
        id = static_cast<uint32_t>(o.id);
        px = static_cast<int32_t>(sx), py = static_cast<int32_t>(sy);
        return true;
    }
    return false;
}

struct Orders {
    uint64_t moves = 0, attacks = 0, stops = 0, rejected = 0;
    static Orders of(AppProbe& a) {
        const game::BattleOrderStats& s = a.session()->order_stats();
        return {s.moves, s.attacks, s.stops, s.rejected};
    }
    bool operator==(const Orders&) const = default;
};

// A chord gesture: `first` pressed, the other button `gap` frames later, both held while the pointer moves right, then
// released (`release_first_first`: `first` up before the other); `repress`: the second button is let go and pressed again
// mid-orbit (ChordDraining). Checks the camera yawed and no selection or order came out of it.
ScriptStep step_chord(std::string name, ui::Button first, bool release_first_first, bool repress, bool lose_focus = false) {
    struct State {
        int n = 0;
        float yaw0 = 0;
        Orders o0;
        std::vector<uint32_t> sel0;
    };
    auto st = std::make_shared<State>();
    return {std::move(name), [st, first, release_first_first, repress, lose_focus](AppProbe& a, ui::InputFrame& f) {
                if (!a.session() || a.screen() != Screen::Battle) return false;
                a.control().hold_sim = false;
                const uint8_t b1 = ui::button_bit(first);
                const uint8_t b2 = ui::button_bit(first == ui::Button::Left ? ui::Button::Right : ui::Button::Left);
                const int32_t w = static_cast<int32_t>(a.width()), h = static_cast<int32_t>(a.height());
                const int n = st->n++;
                f.mouse_inside = true;
                f.mouse_x = w / 2 + std::max(0, n - 2) * std::max(2, w / 200);
                f.mouse_y = h * 2 / 5;
                if (n == 0) {
                    st->yaw0 = a.battle_camera().yaw_deg();
                    st->o0 = Orders::of(a);
                    st->sel0 = a.selection();
                    return false;  // a hover frame
                }
                if (n == 1) {
                    f.buttons_down = b1;
                    f.buttons_pressed = b1;
                    return false;
                }
                if (n == 2) {
                    f.buttons_down = static_cast<uint8_t>(b1 | b2);
                    f.buttons_pressed = b2;
                    return false;
                }
                if (n < 22) {
                    f.buttons_down = static_cast<uint8_t>(b1 | b2);
                    if (repress && n == 10) {  // the second button up (draining) ...
                        f.buttons_down = b1;
                        f.buttons_released = b2;
                    } else if (repress && n == 11) {  // ... and down again the next frame
                        f.buttons_pressed = b2;
                    }
                    if (lose_focus && n == 15) {
                        const bool locked = a.battle_camera().wants_cursor_lock();
                        a.lose_focus_for_test();
                        std::printf("script: camera playtest - focus lost mid-orbit (cursor lock wanted before %d, after %d)\n", locked ? 1 : 0,
                                    a.battle_camera().wants_cursor_lock() ? 1 : 0);
                        if (a.battle_camera().wants_cursor_lock()) cam_fail(a, "focus loss mid-orbit kept the cursor lock");
                    }
                    return false;
                }
                if (n == 22) {
                    f.buttons_down = release_first_first ? b2 : b1;
                    f.buttons_released = release_first_first ? b1 : b2;
                    return false;
                }
                if (n == 23) {
                    f.buttons_released = release_first_first ? b2 : b1;
                    return false;
                }
                if (n < 30) return false;  // a few ticks for anything the chord might have emitted to be routed
                float dyaw = std::fabs(a.battle_camera().yaw_deg() - st->yaw0);
                if (dyaw > 180.0f) dyaw = 360.0f - dyaw;
                const Orders o = Orders::of(a);
                std::printf("script: camera playtest - chord yaw %.1f deg, selection %zu -> %zu, moves %llu -> %llu, attacks %llu -> %llu, "
                            "rejected %llu -> %llu, cursor lock %d\n", static_cast<double>(dyaw), st->sel0.size(), a.selection().size(),
                            static_cast<unsigned long long>(st->o0.moves), static_cast<unsigned long long>(o.moves),
                            static_cast<unsigned long long>(st->o0.attacks), static_cast<unsigned long long>(o.attacks),
                            static_cast<unsigned long long>(st->o0.rejected), static_cast<unsigned long long>(o.rejected),
                            a.battle_camera().wants_cursor_lock() ? 1 : 0);
                if (!lose_focus && dyaw < 3.0f) cam_fail(a, "chord did not orbit (" + std::to_string(dyaw) + " deg)");
                if (a.selection() != st->sel0) cam_fail(a, "chord changed the selection");
                if (!(o == st->o0)) cam_fail(a, "chord emitted an order");
                if (a.battle_camera().wants_cursor_lock()) cam_fail(a, "cursor still locked after the chord");
                return true;
            },
            400};
}

// A left click on the first local unit on screen: the selection becomes that unit (the next ordinary click after a chord).
ScriptStep step_click_unit(std::string name, bool double_click) {
    struct State {
        int n = 0, hover = 0;
        uint32_t id = 0;
        int32_t x = 0, y = 0;
    };
    auto st = std::make_shared<State>();
    return {std::move(name), [st, double_click](AppProbe& a, ui::InputFrame& f) {
                if (!a.session() || a.screen() != Screen::Battle) return false;
                a.control().hold_sim = true;  // the unit stays under the pixel
                if (st->n == 0) {
                    camera_on_local_units(a);
                    st->n = 1;
                    return false;
                }
                if (st->n < 12) {  // the camera settles
                    ++st->n;
                    return false;
                }
                if (st->id == 0 && !local_unit_pixel(a, st->id, st->x, st->y)) {
                    std::printf("script: camera playtest - no local unit on screen, %s skipped\n", "the unit click");
                    a.control().hold_sim = false;
                    return true;
                }
                f.mouse_inside = true;
                f.mouse_x = st->x, f.mouse_y = st->y;
                if (st->n == 12) {
                    if (a.hover_ship() == 0 && ++st->hover < 30) return false;
                    st->n = 13;
                    return false;
                }
                const uint8_t bit = ui::button_bit(ui::Button::Left);
                const int k = st->n++ - 13;  // 0 press, 1 release, (double: 2 press, 3 release), then a few frames
                if (k == 0 || (double_click && k == 2)) {
                    f.buttons_down = f.buttons_pressed = bit;
                    return false;
                }
                if (k == 1 || (double_click && k == 3)) {
                    f.buttons_released = bit;
                    return false;
                }
                if (k < 8) return false;
                a.control().hold_sim = false;
                const std::vector<uint32_t>& sel = a.selection();
                const bool has = std::find(sel.begin(), sel.end(), st->id) != sel.end();
                std::printf("script: camera playtest - %s on unit %u: selection %zu, has it %d\n", double_click ? "double click" : "click",
                            st->id, sel.size(), has ? 1 : 0);
                if (!has) cam_fail(a, std::string(double_click ? "double click" : "click") + " on a unit did not select it");
                return true;
            },
            300};
}

}  // namespace

ScriptStep step_tactical360_on() {
    return {"Tactical 360 on (camera playtest)", [](AppProbe& a, ui::InputFrame&) {
                if (!a.battle_view().active()) return false;
                ui::CameraTuning t = a.battle_camera().tuning();
                t.mode = ui::TacticalCameraMode::Tactical360;
                t.chord_orbit = true;
                a.battle_camera().set_tuning(t);
                std::printf("script: camera playtest - Tactical 360 on, chord orbit on (%s)\n", a.battle_view().space() ? "space" : "land");
                if (!a.battle_camera().tactical360()) cam_fail(a, "Tactical 360 did not turn on");
                return true;
            }};
}

void add_camera_playtest_steps(std::vector<ScriptStep>& s, const std::string& prefix) {
    s.push_back(step_wait("camera playtest: on the local units", [](AppProbe& a) {
        camera_on_local_units(a);
        a.battle_camera().ease_reset();
        return true;
    }));
    s.push_back(step_ticks("camera playtest: settle", 20));

    // 1. Ctrl + MMB orbit, the pointer moving down at a steady rate: in space through both poles (over 360 degrees) with
    // no reversal of the pitch direction; on land up to the pitch limits, the eye above the terrain throughout.
    {
        struct Orbit {
            int n = 0, reversals = 0, sign = 0;
            Vec3 prev{};
            double total = 0;
            float max_step = 0, min_clear = 1e9f;
        };
        auto st = std::make_shared<Orbit>();
        s.push_back({"camera playtest: Ctrl + MMB orbit", [st](AppProbe& a, ui::InputFrame& f) {
                         if (a.screen() != Screen::Battle) return false;
                         a.control().hold_sim = true;
                         const int32_t w = static_cast<int32_t>(a.width()), h = static_cast<int32_t>(a.height());
                         const bool space = a.battle_view().space();
                         const int frames = 80;
                         const int n = st->n++;
                         f.mouse_inside = true;
                         f.mouse_x = w / 2;
                         f.mouse_y = h / 3 + std::max(0, n - 1) * std::max(1, h / 40);
                         f.keys_down.set(ui::vk::kControl);
                         const uint8_t mb = ui::button_bit(ui::Button::Middle);
                         const ui::View v = cam_view(a);
                         if (n >= 2 && n <= frames) {
                             const float c = std::clamp(dot3(st->prev, v.forward), -1.0f, 1.0f);
                             const float step = std::acos(c) * kRadToDeg;
                             st->total += step;
                             st->max_step = std::max(st->max_step, step);
                             if (step > 15.0f)  // the jump frame, for the diagnosis
                                 std::printf("script: camera playtest - orbit jump at frame %d: %.1f deg, forward (%.2f %.2f %.2f), up z %.2f, pitch %.1f, "
                                             "yaw %.1f, roll %.1f\n", n, static_cast<double>(step), static_cast<double>(v.forward.x),
                                             static_cast<double>(v.forward.y), static_cast<double>(v.forward.z), static_cast<double>(v.up.z),
                                             static_cast<double>(a.battle_camera().pitch_deg()), static_cast<double>(a.battle_camera().yaw_deg()),
                                             static_cast<double>(a.battle_camera().roll_deg()));
                             if (step > 0.05f) {
                                 const int sg = dot3(cross3(st->prev, v.forward), v.right) > 0.0f ? 1 : -1;
                                 if (st->sign != 0 && sg != st->sign) ++st->reversals;
                                 st->sign = sg;
                             }
                         }
                         st->prev = v.forward;
                         if (const terrain::Terrain* t = land_terrain(a)) st->min_clear = std::min(st->min_clear, v.eye.z - t->sample_height(v.eye.x, v.eye.y));
                         if (n == 0) {
                             f.buttons_down = f.buttons_pressed = mb;
                             return false;
                         }
                         if (n <= frames) {
                             f.buttons_down = mb;
                             return false;
                         }
                         f.buttons_released = mb;
                         std::printf("script: camera playtest - %s orbit: %.0f deg swept, largest step %.1f deg, %d reversal(s)%s\n",
                                     space ? "space" : "land", st->total, static_cast<double>(st->max_step), st->reversals,
                                     space ? "" : (", eye at least " + std::to_string(static_cast<int>(st->min_clear)) + " above the terrain").c_str());
                         if (st->max_step > 15.0f) cam_fail(a, "orbit jumped " + std::to_string(st->max_step) + " deg in a frame");
                         if (st->reversals) cam_fail(a, "orbit pitch direction reversed " + std::to_string(st->reversals) + " time(s)");
                         if (space && st->total < 300.0) cam_fail(a, "space orbit swept only " + std::to_string(st->total) + " deg (not through both poles)");
                         if (!space && st->min_clear < 0.0f) cam_fail(a, "the eye went under the terrain (" + std::to_string(st->min_clear) + ")");
                         a.control().hold_sim = false;
                         return true;
                     },
                     300});
    }
    s.push_back(step_shot(prefix + "_t360_orbit.png"));

    // 2. Alt + MMB roll, then Backslash levels the horizon.
    {
        auto n = std::make_shared<int>(0);
        s.push_back({"camera playtest: Alt + MMB roll", [n](AppProbe& a, ui::InputFrame& f) {
                         a.control().hold_sim = true;
                         const int32_t w = static_cast<int32_t>(a.width()), h = static_cast<int32_t>(a.height());
                         const uint8_t mb = ui::button_bit(ui::Button::Middle);
                         const int k = (*n)++;
                         f.mouse_inside = true;
                         f.mouse_x = w / 3 + k * std::max(1, w / 60);
                         f.mouse_y = h / 2;
                         f.keys_down.set(ui::vk::kAlt);
                         if (k == 0) {
                             f.buttons_down = f.buttons_pressed = mb;
                             return false;
                         }
                         if (k < 16) {
                             f.buttons_down = mb;
                             return false;
                         }
                         f.buttons_released = mb;
                         std::printf("script: camera playtest - rolled %.1f deg\n", static_cast<double>(a.battle_camera().roll_deg()));
                         if (std::fabs(a.battle_camera().roll_deg()) < 20.0f) cam_fail(a, "Alt + MMB did not roll");
                         return true;
                     },
                     100});
    }
    s.push_back(step_shot(prefix + "_t360_rolled.png"));
    s.push_back(step_key("camera playtest: Backslash", ui::vk::kOem5));
    s.push_back(step_wait("camera playtest: horizon level", [](AppProbe& a) {
        static int waited = 0;
        a.control().hold_sim = true;
        const bool level = std::fabs(a.battle_camera().roll_deg()) < 1.0f && cam_view(a).up.z > 0.0f;
        if (!level && ++waited < 150) return false;
        std::printf("script: camera playtest - Backslash: roll %.2f deg after %d frames\n", static_cast<double>(a.battle_camera().roll_deg()), waited);
        if (!level) cam_fail(a, "Backslash did not level the horizon");
        waited = 0;
        return true;
    }, 300));

    // 3. MMB grab-pan: the grabbed ground point stays under the pointer.
    {
        struct Grab {
            int n = 0;
            bool anchored = false;
            Vec3 anchor{};
            float max_err = 0;
        };
        auto st = std::make_shared<Grab>();
        s.push_back({"camera playtest: MMB grab-pan", [st](AppProbe& a, ui::InputFrame& f) {
                         a.control().hold_sim = true;
                         const int32_t w = static_cast<int32_t>(a.width()), h = static_cast<int32_t>(a.height());
                         const uint8_t mb = ui::button_bit(ui::Button::Middle);
                         const int k = st->n++;
                         const int32_t x = w / 2 + k * std::max(1, w / 120), y = h * 11 / 20 + k * std::max(1, h / 200);
                         f.mouse_inside = true;
                         f.mouse_x = x, f.mouse_y = y;
                         if (k == 0) {
                             st->anchored = ground_hit(a, cam_view(a), x, y, st->anchor);
                             f.buttons_down = f.buttons_pressed = mb;
                             return false;
                         }
                         if (k >= 3 && st->anchored) {  // the pose of the frame before (this frame's input is applied after)
                             float sx = 0, sy = 0;
                             const int32_t px = w / 2 + (k - 1) * std::max(1, w / 120), py = h * 11 / 20 + (k - 1) * std::max(1, h / 200);
                             if (ui::project(cam_view(a), st->anchor, sx, sy))
                                 st->max_err = std::max(st->max_err, std::hypot(sx - (static_cast<float>(px) + 0.5f), sy - (static_cast<float>(py) + 0.5f)));
                         }
                         if (k < 24) {
                             f.buttons_down = mb;
                             return false;
                         }
                         f.buttons_released = mb;
                         std::printf("script: camera playtest - grab-pan: anchored %d, grabbed point at most %.2f px from the pointer\n",
                                     st->anchored ? 1 : 0, static_cast<double>(st->max_err));
                         if (!st->anchored) cam_fail(a, "grab-pan found no ground under the pointer");
                         else if (st->max_err > 3.0f) cam_fail(a, "grab-pan drifted " + std::to_string(st->max_err) + " px from the pointer");
                         return true;
                     },
                     100});
    }

    // 4. Wheel zoom out to the overview and back in: no FrameEffectAlpha cross-fade, the overview level moves one way;
    // Insert still cross-fades.
    {
        struct Zoom {
            int n = 0, back = 0, levels_max = 0;
            uint32_t changes0 = 0;
            int32_t last = 0;
            bool flicker = false;
        };
        auto st = std::make_shared<Zoom>();
        s.push_back({"camera playtest: wheel zoom out", [st](AppProbe& a, ui::InputFrame& f) {
                         a.control().hold_sim = true;
                         ui::TacticalCameraController& c = a.battle_camera();
                         f.mouse_inside = true;
                         f.mouse_x = static_cast<int32_t>(a.width()) / 2, f.mouse_y = static_cast<int32_t>(a.height()) / 2;
                         if (st->n++ == 0) {
                             st->changes0 = c.overview_changes();
                             st->last = c.overview_level();
                         }
                         if (c.overview_level() < st->last) st->flicker = true;
                         st->last = c.overview_level();
                         st->levels_max = std::max(st->levels_max, c.overview_level());
                         if (st->n <= 90) {
                             f.wheel = -1.0f;
                             return false;
                         }
                         if (st->n < 110) return false;  // the zoom settles
                         std::printf("script: camera playtest - wheel out: overview level %d (max %d of %d), cross-fades %u, distance %.0f\n",
                                     c.overview_level(), st->levels_max, c.max_overview_level(), c.overview_changes() - st->changes0,
                                     static_cast<double>(c.distance()));
                         if (c.overview_changes() != st->changes0) cam_fail(a, "wheel zoom triggered the FrameEffectAlpha cross-fade");
                         if (st->flicker) cam_fail(a, "overview level went back while zooming out (flicker)");
                         return true;
                     },
                     300});
        s.push_back(step_shot(prefix + "_t360_overview.png"));
        s.push_back({"camera playtest: wheel zoom in", [st](AppProbe& a, ui::InputFrame& f) {
                         a.control().hold_sim = true;
                         ui::TacticalCameraController& c = a.battle_camera();
                         f.mouse_inside = true;
                         f.mouse_x = static_cast<int32_t>(a.width()) / 2, f.mouse_y = static_cast<int32_t>(a.height()) / 2;
                         if (st->back++ == 0) {
                             st->changes0 = c.overview_changes();
                             st->last = c.overview_level();
                             st->flicker = false;
                         }
                         if (c.overview_level() > st->last) st->flicker = true;
                         st->last = c.overview_level();
                         if (st->back <= 90) {
                             f.wheel = 1.0f;
                             return false;
                         }
                         if (st->back < 110) return false;
                         std::printf("script: camera playtest - wheel in: overview level %d, cross-fades %u, distance %.0f\n", c.overview_level(),
                                     c.overview_changes() - st->changes0, static_cast<double>(c.distance()));
                         if (c.overview_changes() != st->changes0) cam_fail(a, "wheel zoom in triggered the FrameEffectAlpha cross-fade");
                         if (st->flicker) cam_fail(a, "overview level went up while zooming in (flicker)");
                         st->changes0 = c.overview_changes();
                         return true;
                     },
                     300});
        s.push_back(step_hotkey("camera playtest: Insert", ui::hk::kTacticalOverview));
        s.push_back(step_wait("camera playtest: Insert cross-fades", [st](AppProbe& a) {
            static int waited = 0;
            a.control().hold_sim = true;
            const bool faded = a.battle_camera().overview_changes() != st->changes0;
            if (!faded && ++waited < 30) return false;
            std::printf("script: camera playtest - Insert: overview level %d, cross-fade %d\n", a.battle_camera().overview_level(), faded ? 1 : 0);
            if (!faded) cam_fail(a, "Insert did not cross-fade");
            a.battle_camera().set_overview(0);
            waited = 0;
            a.control().hold_sim = false;
            return true;
        }, 100));
    }
    s.push_back(step_ticks("camera playtest: overview settles", 20));

    // 5. The radar footprint of shallow, rolled, inverted and (space) upward views.
    {
        struct Poses {
            int k = 0, settle = 0;
            ScriptStep shot;
        };
        auto st = std::make_shared<Poses>();
        s.push_back({"camera playtest: radar footprints", [st, prefix](AppProbe& a, ui::InputFrame& f) {
                         a.control().hold_sim = true;
                         ui::TacticalCameraController& c = a.battle_camera();
                         const bool space = a.battle_view().space();
                         static const char* kNames[] = {"shallow", "rolled", "inverted", "up"};
                         const int count = space ? 4 : 3;
                         if (st->k >= count) {
                             c.ease_reset();
                             a.control().hold_sim = false;
                             return true;
                         }
                         if (st->settle == 0) {  // back to the default pose, eased
                             c.clear_transient_state();
                             c.ease_reset();
                             c.level_horizon();
                         }
                         if (st->settle == 40) {  // eased in: set the pose
                             pitch_forward_to(a, st->k == 3 ? 0.6f : -0.08f);
                             if (st->k == 1 || st->k == 2) c.roll(90.0f);
                             if (st->k == 2) c.roll(90.0f);
                             st->shot = step_shot(prefix + "_t360_radar_" + kNames[st->k] + ".png");
                         }
                         if (++st->settle < 43) return false;
                         if (st->settle == 43) {
                             const ui::View v = cam_view(a);
                             const Vec3 piv = c.look_at();
                             const terrain::Terrain* t = land_terrain(a);
                             const float gz = t ? t->sample_height(piv.x, piv.y) : piv.z;
                             const ui::RadarFootprint fp = ui::tactical_radar_footprint(v, gz, piv);
                             std::string why;
                             const bool ok = radar_ok(fp, why);
                             std::printf("script: camera playtest - radar %s (forward z %.2f, up z %.2f, roll %.0f): %s, %u vertices, ok %d\n",
                                         kNames[st->k], static_cast<double>(v.forward.z), static_cast<double>(v.up.z),
                                         static_cast<double>(c.roll_deg()), fp.has_polygon ? "polygon" : "heading marker", fp.count, ok ? 1 : 0);
                             if (!ok) cam_fail(a, std::string("radar ") + kNames[st->k] + ": " + why);
                             // An orbit looks at its pivot, which is on the radar plane: an upward view has the eye below the plane,
                             // so the plane is in front and a ground polygon is right. The heading marker (no ground in view) is the
                             // unit test's (test_camera_rework.cpp section 3, eye above the plane looking straight up).
                             if (st->k == 3 && fp.has_polygon && v.eye.z > gz) cam_fail(a, "radar: an upward view from above the plane drew a ground polygon");
                         }
                         if (!st->shot.run(a, f)) return false;
                         a.control().hold_sim = true;
                         ++st->k;
                         st->settle = 0;
                         return false;
                     },
                     3000});
    }
    s.push_back(step_ticks("camera playtest: reset settles", 30));

    // 6. Ctrl + Space frames and follows the selection (the HUD stays up: no Movie Mode); a pan releases it.
    {
        auto n = std::make_shared<int>(0);
        s.push_back({"camera playtest: Ctrl + Space follows", [n](AppProbe& a, ui::InputFrame& f) {
                         a.control().hold_sim = false;
                         Vec3 sc{};
                         if (*n == 0 && (a.selection().empty() || !selection_centre(a, sc))) {
                             std::printf("script: camera playtest - nothing selected, Ctrl + Space skipped\n");
                             return true;
                         }
                         const int k = (*n)++;
                         f.keys_down.set(ui::vk::kControl);
                         if (k == 1) {
                             f.keys_down.set(ui::vk::kSpace);
                             f.keys_pressed.set(ui::vk::kSpace);
                         }
                         if (k < 60) return false;
                         const bool hud = a.ui().tactical_hud.stats().quads > 0;
                         selection_centre(a, sc);
                         const Vec3 la = a.battle_camera().look_at();
                         const float off = std::hypot(la.x - sc.x, la.y - sc.y);
                         std::printf("script: camera playtest - Ctrl + Space: following %d, pivot %.0f from the selection, HUD drawn %d\n",
                                     a.battle_camera().following() ? 1 : 0, static_cast<double>(off), hud ? 1 : 0);
                         if (!a.battle_camera().following()) cam_fail(a, "Ctrl + Space did not follow the selection");
                         if (!hud) cam_fail(a, "Ctrl + Space hid the HUD (Movie Mode)");
                         if (a.battle_cam_active()) cam_fail(a, "Ctrl + Space started Movie Mode");
                         return true;
                     },
                     200});
        auto m = std::make_shared<int>(0);
        s.push_back({"camera playtest: a pan releases the follow", [m](AppProbe& a, ui::InputFrame& f) {
                         if (!a.battle_camera().following() && *m == 0) return true;  // skipped above
                         const int32_t w = static_cast<int32_t>(a.width()), h = static_cast<int32_t>(a.height());
                         const uint8_t mb = ui::button_bit(ui::Button::Middle);
                         const int k = (*m)++;
                         f.mouse_inside = true;
                         f.mouse_x = w / 2 + k * 6, f.mouse_y = h / 2;
                         if (k == 0) {
                             f.buttons_down = f.buttons_pressed = mb;
                             return false;
                         }
                         if (k < 8) {
                             f.buttons_down = mb;
                             return false;
                         }
                         f.buttons_released = mb;
                         std::printf("script: camera playtest - after a pan: following %d\n", a.battle_camera().following() ? 1 : 0);
                         if (a.battle_camera().following()) cam_fail(a, "a pan did not release the follow");
                         return true;
                     },
                     100});
    }

    // 6b. A cinematic hands the camera back: Cinematic View (SavedCamera::save_once at cinematic mode on) then Esc
    // (restore + apply_camera_tuning) leaves the Tactical 360 pose, pivot and mode as they were, with no drag or lock.
    {
        struct Pose {
            Vec3 look{};
            float yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
            bool on = false;
            int n = 0;
        };
        auto p = std::make_shared<Pose>();
        s.push_back(step_wait("camera playtest: posed before a cinematic", [p](AppProbe& a) {
            ui::TacticalCameraController& c = a.battle_camera();
            a.control().hold_sim = true;
            c.stop_follow();
            c.rotate(50.0f, 15.0f);
            c.roll(30.0f);
            p->look = c.look_at(), p->yaw = c.yaw_deg(), p->pitch = c.pitch_deg(), p->roll = c.roll_deg();
            return true;
        }));
        s.push_back(step_hotkey("camera playtest: Cinematic View", ui::hk::kCinematicView));
        s.push_back({"camera playtest: cinematic on, then Esc", [p](AppProbe& a, ui::InputFrame& f) {
                         const int k = p->n++;
                         if (a.battle_cam_active()) p->on = true;
                         if (k == 30 && p->on) {
                             f.keys_down.set(ui::vk::kEscape);
                             f.keys_pressed.set(ui::vk::kEscape);
                         }
                         return k >= 30;
                     },
                     100});
        s.push_back(step_wait("camera playtest: cinematic handed back", [p](AppProbe& a) {
            if (!p->on) {
                std::printf("script: camera playtest - Cinematic View did not start (In_Game_Cinematics off?): handoff not checked\n");
                a.control().notes.push_back("camera playtest: Cinematic View did not start");
                a.control().hold_sim = false;
                return true;
            }
            if (a.battle_cam_active()) return false;
            ui::TacticalCameraController& c = a.battle_camera();
            const Vec3 la = c.look_at();
            const float moved = std::hypot(la.x - p->look.x, la.y - p->look.y);
            const auto dang = [](float x, float y) { return std::fabs(std::remainder(x - y, 360.0f)); };
            const float dy = dang(c.yaw_deg(), p->yaw), dp = dang(c.pitch_deg(), p->pitch), dr = dang(c.roll_deg(), p->roll);
            std::printf("script: camera playtest - cinematic handed back: pivot moved %.1f, yaw %.2f / pitch %.2f / roll %.2f deg off, "
                        "Tactical 360 %d, drag %d, cursor lock %d\n",
                        static_cast<double>(moved), static_cast<double>(dy), static_cast<double>(dp), static_cast<double>(dr),
                        c.tactical360() ? 1 : 0, static_cast<int>(c.drag()), c.wants_cursor_lock() ? 1 : 0);
            if (moved > 1.0f || dy > 0.5f || dp > 0.5f || dr > 0.5f) cam_fail(a, "the cinematic did not hand the camera pose back");
            if (!c.tactical360()) cam_fail(a, "the cinematic dropped Tactical 360");
            if (c.drag() != ui::TacticalCameraController::Drag::None || c.wants_cursor_lock()) cam_fail(a, "the cinematic left a drag or cursor lock");
            a.control().hold_sim = false;
            return true;
        }, 300));
    }

    // 7. End keeps the pivot; Home returns to the map's home.
    {
        auto p0 = std::make_shared<Vec3>();
        s.push_back(step_wait("camera playtest: turned before End", [p0](AppProbe& a) {
            a.control().hold_sim = true;
            a.battle_camera().stop_follow();
            a.battle_camera().rotate(35.0f, 12.0f);
            *p0 = a.battle_camera().look_at();
            return true;
        }));
        s.push_back(step_hotkey("camera playtest: End", ui::hk::kCameraReset));
        s.push_back(step_wait("camera playtest: End settled", [p0](AppProbe& a) {
            static int waited = 0;
            a.control().hold_sim = true;
            if (++waited < 90) return false;
            const Vec3 la = a.battle_camera().look_at();
            const float moved = std::hypot(la.x - p0->x, la.y - p0->y);
            std::printf("script: camera playtest - End: pivot moved %.1f, orientation at defaults %d\n", static_cast<double>(moved),
                        a.battle_camera().pitch_yaw_at_defaults() ? 1 : 0);
            if (moved > 2.0f) cam_fail(a, "End moved the pivot " + std::to_string(moved));
            if (!a.battle_camera().pitch_yaw_at_defaults()) cam_fail(a, "End did not restore the default orientation");
            waited = 0;
            a.battle_camera().pan(600.0f, 400.0f);
            return true;
        }, 200));
        s.push_back(step_hotkey("camera playtest: Home", ui::hk::kCameraHome));
        s.push_back(step_wait("camera playtest: Home settled", [](AppProbe& a) {
            static int waited = 0;
            a.control().hold_sim = true;
            if (++waited < 120) return false;
            // the map's home as the look-at bounds clamp it (the frame bounds the look-at by the view in both modes, #297)
            ui::TacticalCameraController probe = a.battle_camera();
            probe.set_look_at(a.battle_camera().home_look_at());
            probe.bound_look_at(static_cast<float>(a.width()) / static_cast<float>(std::max(1u, a.height())));  // as App::frame does (#297)
            const Vec3 la = a.battle_camera().look_at(), home = probe.look_at(), raw = a.battle_camera().home_look_at();
            const float off = std::hypot(la.x - home.x, la.y - home.y);
            std::printf("script: camera playtest - Home: pivot %.1f from the map's home (%.0f, %.0f; clamped to the look-at bound %.0f, %.0f)\n",
                        static_cast<double>(off), static_cast<double>(raw.x), static_cast<double>(raw.y), static_cast<double>(home.x),
                        static_cast<double>(home.y));
            if (off > 50.0f) cam_fail(a, "Home left the pivot " + std::to_string(off) + " from the map's home");
            waited = 0;
            a.control().hold_sim = false;
            return true;
        }, 300));
    }

    // 8. The LMB + RMB chord (#1181): both press orders, both release orders, a re-press while draining; then the next
    // ordinary click, a double click, a box selection and a double-press move; a focus loss mid-orbit.
    s.push_back(step_wait("camera playtest: chord on the local units", [](AppProbe& a) {
        camera_on_local_units(a);
        return true;
    }));
    s.push_back(step_ticks("camera playtest: chord settle", 10));
    s.push_back(step_chord("camera playtest: chord L then R, L released first", ui::Button::Left, true, false));
    s.push_back(step_chord("camera playtest: chord R then L, R released first", ui::Button::Right, true, false));
    s.push_back(step_chord("camera playtest: chord L then R, R released first", ui::Button::Left, false, false));
    s.push_back(step_chord("camera playtest: chord re-pressed while draining", ui::Button::Left, true, true));
    s.push_back(step_click_unit("camera playtest: the next click selects", false));
    s.push_back(step_click_unit("camera playtest: same-type double click", true));
    {
        auto n = std::make_shared<int>(0);
        s.push_back({"camera playtest: rapid box selection", [n](AppProbe& a, ui::InputFrame& f) {
                         const int32_t w = static_cast<int32_t>(a.width()), h = static_cast<int32_t>(a.height());
                         const uint8_t bit = ui::button_bit(ui::Button::Left);
                         const int k = (*n)++;
                         if (k == 0) a.clear_selection();
                         f.mouse_inside = true;
                         const int32_t x0 = w / 20, y0 = h / 20, x1 = w - w / 20, y1 = h * 7 / 10;
                         f.mouse_x = k == 0 ? x0 : k == 1 ? (x0 + x1) / 2 : x1;
                         f.mouse_y = k == 0 ? y0 : k == 1 ? (y0 + y1) / 2 : y1;
                         if (k == 0) {
                             f.buttons_down = f.buttons_pressed = bit;
                             return false;
                         }
                         if (k < 3) {
                             f.buttons_down = bit;
                             return false;
                         }
                         if (k == 3) {
                             f.buttons_released = bit;
                             return false;
                         }
                         if (k < 8) return false;
                         std::printf("script: camera playtest - box selection: %zu selected\n", a.selection().size());
                         if (a.selection().empty()) cam_fail(a, "a rapid box selection selected nothing");
                         return true;
                     },
                     100});
    }
    {
        struct Dbl {
            int n = 0;
            uint64_t moves0 = 0;
        };
        auto st = std::make_shared<Dbl>();
        s.push_back({"camera playtest: double-press move", [st](AppProbe& a, ui::InputFrame& f) {
                         if (!a.session()) return false;
                         a.control().hold_sim = false;
                         const int32_t w = static_cast<int32_t>(a.width()), h = static_cast<int32_t>(a.height());
                         const uint8_t bit = ui::button_bit(ui::Button::Right);
                         const int k = st->n++;
                         if (k == 0) st->moves0 = a.session()->order_stats().moves;
                         f.mouse_inside = true;
                         f.mouse_x = w / 2 + w / 10, f.mouse_y = h / 2 + h / 12;
                         if (a.selection().empty()) {
                             std::printf("script: camera playtest - nothing selected, the double-press move skipped\n");
                             return true;
                         }
                         if (k == 1 || k == 3) {
                             f.buttons_down = f.buttons_pressed = bit;
                             return false;
                         }
                         if (k == 2 || k == 4) {
                             f.buttons_released = bit;
                             return false;
                         }
                         if (k < 40) return false;
                         const uint64_t moves = a.session()->order_stats().moves;
                         std::printf("script: camera playtest - double-press move: moves %llu -> %llu\n", static_cast<unsigned long long>(st->moves0),
                                     static_cast<unsigned long long>(moves));
                         if (moves <= st->moves0) cam_fail(a, "a double-press move was not routed");
                         return true;
                     },
                     200});
    }
    s.push_back(step_chord("camera playtest: focus lost mid-orbit", ui::Button::Left, true, false, true));
    s.push_back(step_click_unit("camera playtest: a click after the focus loss", false));
    s.push_back(step_wait("camera playtest: done", [](AppProbe& a) {
        a.control().hold_sim = false;
        std::printf("script: camera playtest - done (%s)\n", a.battle_view().space() ? "space" : "land");
        return true;
    }));
}

}  // namespace alamo_game_app::script
