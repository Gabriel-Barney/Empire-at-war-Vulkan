// StoryOverlay camera adapter, scene rendering and galactic rewards.
#include "game_app.hpp"
#include "alamo/game/live_session_host.hpp"

namespace alamo_game_app {

uint32_t App::story_frame() const {
    if (!session_) {
        const auto* live = game::live_session_host_ptr(session_ui_.live_sim);
        return (live && live->in_battle() && bview_.active())
                   ? static_cast<uint32_t>(session_ui_.live_story.state.battle_frame)
                   : 0u;
    }
    const auto b = sim::live_battle_view(battle());
    return b ? static_cast<uint32_t>(b->frame()) : 0u;
}

// The mode's game seconds (the SCROLL_CAMERA mover's clock, 0x44a3f0: mode frame / 30): the battle's frames in a battle,
// else the host's.
double App::story_game_seconds() const {
    if (!session_) {
        const auto* live = game::live_session_host_ptr(session_ui_.live_sim);
        if (!live) return 0.0;
        const uint64_t f = (live->in_battle() && bview_.active()) ? session_ui_.live_story.state.battle_frame
                                                                  : session_ui_.live_story.state.host_frame;
        return static_cast<double>(f) / ScriptCamera::kFps;
    }
    if (const auto b = sim::live_battle_view(battle())) return static_cast<double>(b->frame()) / ScriptCamera::kFps;
    return session_ ? static_cast<double>(session_->host().frame()) / ScriptCamera::kFps : 0.0;
}

// The attached object's drawn frame (§2.4): the snapshot's transform, z raised by the type's Ranged_Target_Z_Adjust (default
// 6.0) for a model object only (#998: a model-less object is its position + offset).
bool App::story_object_frame(int32_t id, ObjectFrame& out) const {
    if (!bview_.active()) return false;
    const std::vector<render::SnapshotObject>& objs = bview_.frame().objects;  // ascending id
    const auto it = std::lower_bound(objs.begin(), objs.end(), static_cast<objects::ObjectId>(id),
                                     [](const render::SnapshotObject& o, objects::ObjectId v) { return o.id < v; });
    if (it == objs.end() || static_cast<int32_t>(it->id) != id) return false;
    const assets::Mat3x4 m = render::object_transform(*it, 1.0f);
    out.valid = true;
    out.position = {m.m[0][3], m.m[1][3], m.m[2][3]};
    for (int j = 0; j < 3; ++j) out.axis[j] = {m.m[0][j], m.m[1][j], m.m[2][j]};
    static const uint32_t f = objects::find_type_field("Ranged_Target_Z_Adjust");
    const objects::FieldValue* v = f != 0xFFFFFFFFu ? data_.types.value(it->type, f) : nullptr;
    out.position.z += attach_z_adjust((it->flags & render::kSnapDrawable) != 0, v ? &v->f : nullptr);
    return true;
}

ScriptPose App::story_rts_pose() const {
    const ui::CameraParams cp = bview_.camera_params(targets_.width ? targets_.width : 1280, targets_.height ? targets_.height : 720);
    return {cp.eye, cp.target};
}

// The cinematic camera over the RTS params (called with the other cinematic_camera sources).
bool App::story_camera_view(ui::CameraParams& cp) const {
    if (!story_.camera().active() || !bview_.active()) return false;
    const ScriptCamera::Resolver r = [this](int32_t id, ObjectFrame& f) { return story_object_frame(id, f); };
    const ScriptPose p = story_.camera().pose(story_frame(), r);
    cp.eye = p.eye;
    cp.target = p.target;
    cp.up = {0.0f, 0.0f, 1.0f};
    cp.roll = 0.0f;
    const ui::Vec3 d = p.eye - p.target;
    const float dist = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (dist > 0.0f) {
        cp.distance = dist;
        cp.orbit_yaw = std::atan2(d.y, d.x);
        cp.orbit_pitch = std::asin(std::clamp(d.z / dist, -1.0f, 1.0f));
    }
    cp.zfar = std::max(cp.zfar, 10000.0f);
    return true;
}

bool App::story_hides_hud() const {
    return story_.hides_hud() || session_ui_.presenter.cinematic_mode();
}

game::StoryOverlay::Scene App::story_scene() {
    game::StoryOverlay::Scene scene;
    scene.tactical = screen() == Screen::Battle && bview_.active();
    scene.galactic = screen() == Screen::Galactic;
    const auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    scene.battle = battle() != nullptr || (!session_ && live && live->in_battle() && bview_.active());
    scene.frame = story_frame();
    scene.seconds = story_game_seconds();
    scene.camera.pose = [this] { return story_rts_pose(); };
    scene.camera.look = [this, gal = scene.galactic] { return gal ? gview_.camera().look_at() : bview_.camera().look_at(); };
    scene.camera.yaw = [this] { return bview_.camera().yaw_deg(); };
    scene.camera.release = [this] {
        bview_.camera().stop_follow();
        session_ui_.battle.observers.clear_follow();
    };
    scene.camera.center = [this, gal = scene.galactic](ui::Vec3 at) {
        if (gal) gview_.camera().set_look_at({at.x, at.y, 0.0f});
        else bview_.camera().jump_to({at.x, at.y, bview_.camera().look_at().z});
    };
    scene.camera.turn = [this](float yaw) { bview_.camera().set_yaw_deg(yaw); };
    scene.camera.zoom = [this](std::optional<float> f, bool snap) {
        auto& camera = bview_.camera();
        const auto& c = camera.constants();
        const float d = f ? c.distance_min + (c.distance_max - c.distance_min) * *f : c.distance_max;
        if (snap) camera.set_distance(d);
        else camera.set_distance_target(d);
    };
    scene.resolve = [this](int32_t id, ObjectFrame& f) { return story_object_frame(id, f); };
    scene.fog_hidden = [this](bool hidden) { bview_.set_fow_render_hidden(hidden); };
    scene.effects = [this](std::span<const game::StoryOverlay::Lightning> bolts, bool master, bool distance) {
        std::vector<render::BeamInstance> beams;
        uint64_t key = 0x5C170000u;
        for (const auto& l : bolts) {
            render::BeamInstance b;
            b.key = key++;
            b.kind = render::kBeamEnergyWeapon;
            b.start = {l.start.x, l.start.y, l.start.z};
            b.end = {l.end.x, l.end.y, l.end.z};
            b.style.texture.clear();  // bolts only: no ribbon, no dots
            b.style.width = 0.0f;
            b.style.dots = 0;
            b.style.lightning = l.name;
            b.continuous = true;
            beams.push_back(std::move(b));
        }
        bview_.set_script_beams(std::move(beams));
        bview_.set_fog_switches(master, distance);
    };
    scene.commands = [this](const auto& current) { story_camera_commands(current); };
    return scene;
}

// The camera commands of the rewards (legacy docs/re/STORY_PRESENTATION_REWARDS.md §5): POSITION_CAMERA / SCROLL_CAMERA at an object type's
// first instance + an offset, ZOOM_IN / ZOOM_OUT / SELECT_PLANET on the galactic map, the pause rewards.
void App::story_camera_commands(const game::StoryOverlay::Scene& scene) {
    for (const StoryCameraCommand& c : session_ui_.presenter.take_camera_commands()) {
        using K = StoryCameraCommand::Kind;
        const bool gal = scene.galactic;
        ui::Vec3 p;
        // 5.13: ZOOM_IN / ZOOM_OUT act only when the story's TUTORIAL_ZOOM gate (DISABLE_EVENT / ENABLE_EVENT, kind 4) permits.
        bool zoom_gate = true;
#ifdef ALAMO_SIM_HAVE_STORY
        if (const sim::StorySession* st = session_ ? session_->host().story() : nullptr) zoom_gate = st->gui_event_allowed(4);
        else if (!session_ && game::live_session_host_ptr(session_ui_.live_sim))
            zoom_gate = session_ui_.live_story.state.zoom_gate_allowed;
#endif
        if ((c.kind == K::ZoomIn || c.kind == K::ZoomOut) && !zoom_gate) continue;
        switch (c.kind) {
            case K::Position:
            case K::Scroll:
                if (!c.type.empty() && story_type_position(c.type, p))
                    story_.reward_position(scene, {p.x + c.ox, p.y + c.oy, p.z + c.oz}, c.kind == K::Scroll);
                break;
            case K::ZoomIn:
                if (gal && c.type.empty()) {  // 5.13: every shipped ZOOM_IN has no P1: the player's own zoom, into the selected planet
                    if (session_ui_.selected_planet != 0 && !gview_.camera().zoomed())
                        for (const ui::PickSphere& s : gview_.pick_items())
                            if (s.kind == ui::PickKind::Planet && s.id == session_ui_.selected_planet) {
                                gview_.camera().set_look_at({s.center.x, s.center.y, 0.0f});
                                gview_.camera().zoom_to_planet(s.center, s.radius);
                                session_ui_.zoom_planet = s.id;
                            }
                    break;
                }
                [[fallthrough]];
            case K::SelectPlanet:
                if (gal && !c.type.empty() && story_type_position(c.type, p)) {
                    const uint32_t want_type = data_.rules.find_type(c.type);
                    uint32_t id = 0;
                    if (const galactic::GalacticSim* g = galaxy()) {
                        for (const galactic::PlanetState& ps : g->planets())
                            if (ps.type == want_type) {
                                id = static_cast<uint32_t>(g->store().id(ps.object));
                                break;
                            }
                    } else {
                        for (const render::GalacticPlanetSnap& ps : gview_.frame().planets)
                            if (ps.type == want_type) {
                                id = static_cast<uint32_t>(ps.id);
                                break;
                            }
                    }
                    if (id != 0) {
                        if (c.kind == K::SelectPlanet) {
                            session_ui_.selected_planet = id;
                            session_ui_.orders.set_selection({});
                        } else {
                            for (const ui::PickSphere& s : gview_.pick_items())
                                if (s.kind == ui::PickKind::Planet && s.id == id) {
                                    gview_.camera().set_look_at({s.center.x, s.center.y, 0.0f});
                                    gview_.camera().zoom_to_planet(s.center, s.radius);
                                    session_ui_.zoom_planet = id;
                                }
                        }
                    }
                }
                break;
            case K::ZoomOut:
                if (gal && gview_.camera().zoomed()) gview_.camera().zoom_out();
                break;
            // #2034: dedicated play through the Pause / Resume / PauseForStory controls (toggle_pause sends them)
            case K::PauseGame:
                if (!pause_requested_now()) toggle_pause();
                break;
            case K::PauseGalactic:
                if (session_ ? session_->pause_for_story()
                             : game::live_session_host_ptr(session_ui_.live_sim) &&
                                   admitted(submit_control({game::ControlOpKind::PauseForStory, true, game::SimHold::None}))) {
                    controls_.hotkeys.set_paused(true);
                    if (!session_) session_ui_.live_story.state.pause_requested = true;
                }
                break;
            case K::UnpauseGalactic:
                if (pause_requested_now()) toggle_pause();
                break;
        }
    }
}

// The fade quad (§1.3) over the world, the HUD and the bars, under the GUI dialogs (#998): retail adds it, as the bars,
// to layer list 2 of the GUI scene 0x140a619f0 (0x25c2b0, called only by the overlay); the GUI components add theirs
// to list 4 (0x25c190 / 0x25c100) and the scene draws its six lists in order (0x25c8c0) [H]. Here: dialogs layer 0,
// added with the bars before GuiManager::build, whose dialog k draws on layer k.
void App::build_story_fade(ui::HudDrawList& dl, const ui::HudCanvas& canvas, uint32_t w, uint32_t h) const {
    // #1250: the battle dolly's fade to black (0x44b300) on the same quad
    const float a = std::max(story_.alpha(now_s_), session_ui_.transition.zooming() ? gview_.camera().battle_fade_alpha() : 0.0f);
    if (!(a > 0.0f)) return;
    ui::HudQuad q;
    q.min = canvas.pixel_to_canvas(0.0f, static_cast<float>(h));
    q.max = canvas.pixel_to_canvas(static_cast<float>(w), 0.0f);
    q.color = {0, 0, 0, static_cast<uint8_t>(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f)};
    dl.add(0, ui::HudList::Alpha, q);
}

}  // namespace alamo_game_app
