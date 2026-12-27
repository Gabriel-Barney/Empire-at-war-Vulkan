// Presentation only. Fade uses render time, bars and rotation use modal-aware time,
// camera keys use battle frames, and SCROLL_CAMERA follows game seconds.
#include "alamo/core/log.hpp"
#include "alamo/game/story_overlay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "alamo/core/bytes.hpp"

namespace alamo::game {

#ifdef ALAMO_SIM_HAVE_STORY
namespace {

// Play_Lightning_Effect's drawn length in battle frames without a story log (the Lua config default,
// PresentationConfig::lightning_frames). With one, the bolts show as long as the call's block runs (#51 t03: the
// effect's data-driven length, the same in alamo_headless).
constexpr uint32_t kLightningFrames = 30;

// The trailing "@pos", x, y, z of a camera event (bind_presentation.cpp append_position), false when the call had none.
bool resolved_position(const lua::PresentationEvent& e, tactical::Vec3& out) {
    const size_t n = e.args.size();
    if (n < 4) return false;
    const lua::PresentationArg& tag = e.args[n - 4];
    if (tag.kind != lua::PresentationArg::Kind::String || tag.text != "@pos") return false;
    out = {static_cast<float>(e.args[n - 3].number), static_cast<float>(e.args[n - 2].number), static_cast<float>(e.args[n - 1].number)};
    return true;
}

bool truthy(const lua::PresentationArg& a) {
    if (a.kind == lua::PresentationArg::Kind::Bool) return a.b;
    return a.kind == lua::PresentationArg::Kind::Number && a.number > 0.0;
}

double number_or(const lua::PresentationEvent& e, size_t i, double fallback) {
    return i < e.args.size() && e.args[i].kind == lua::PresentationArg::Kind::Number ? e.args[i].number : fallback;
}

// Set_Cinematic_*_Key (8 args: pos, x, y, z, euler, attach, rot, anim) or Transition_* (9: pos, time, ...).
bool key_call(const lua::PresentationEvent& e, bool transition, ScriptKeyCall& k, double& seconds) {
    const size_t o = transition ? 1 : 0;  // the time shifts every later argument
    if (e.args.size() < 8 + o) return false;
    tactical::Vec3 base;
    if (!resolved_position(e, base)) return false;
    k.base = base;
    k.a = static_cast<float>(number_or(e, 1 + o, 0.0));
    k.b = static_cast<float>(number_or(e, 2 + o, 0.0));
    k.c = static_cast<float>(number_or(e, 3 + o, 0.0));
    k.euler = truthy(e.args[4 + o]);
    k.object = e.args[5 + o].kind == lua::PresentationArg::Kind::Object ? e.args[5 + o].id : -1;  // a number is "no object"
    k.use_rotation = truthy(e.args[6 + o]);
    k.animation = truthy(e.args[7 + o]);
    seconds = transition ? number_or(e, 1, 0.0) : 0.0;
    return true;
}

}  // namespace
#endif

void StoryOverlay::step(Mode mode, StoryPlayback& playback, StoryPresenter& presenter, BattleTransition& transition,
                        const Frame& host) {
    begin(mode, playback, presenter, transition);
    if (host.simulation) host.simulation();
    if (host.presentation) host.presentation();
    if (const auto link = host.linked ? host.linked() : std::nullopt) linked_.update(link->frame, link->locked);
    else linked_.reset();
    if (host.rewards) host.rewards();
    // Rewards can replace the campaign, so sample the current scene only now.
    update(host.scene ? host.scene() : Scene{});
    if (host.movies) host.movies();
    if (host.notifications) host.notifications();
}

#ifdef ALAMO_SIM_HAVE_STORY
void StoryOverlay::dispatch(StoryPlayback& playback, const lua::PresentationEvent& e, const Scene& scene, const Events& host) {
    if (!playback.next_event(e.seq)) return;
    using Op = lua::PresentationOp;
    host.cinematic(e);
    if (e.op == Op::PlayBinkMovie && !e.args.empty()) host.movie(e);
    else if (e.op == Op::StopBinkMovie) host.stop_movies();
    else if (e.op == Op::GameMessage || e.op == Op::RemoveAllText || e.op == Op::ObjectHighlight || e.op == Op::ObjectHighlightSmall)
        host.message(e);
    else if (e.op == Op::ActivateRetryDialog) host.retry();
    script(e, scene, host.log);
    if (scene.battle && (e.op == Op::LockControls || e.op == Op::StartCinematicMode || e.op == Op::EndCinematicMode ||
                         e.op == Op::StartCinematicCamera || e.op == Op::EndCinematicCamera))
        linked_.script_controls();
}

#endif

void StoryOverlay::load(std::optional<std::vector<uint8_t>> bytes, Screen screen) {
    pending_ = std::move(bytes);
    restore_screen_ = screen;
}

void StoryOverlay::begin(Mode mode, StoryPlayback& playback, StoryPresenter& presenter, BattleTransition& transition) {
    now_ = mode.now;
    clock_.advance(now_, mode.modal);
    const auto change = playback.mode(mode.screen, mode.battle, mode.session);
    if (change.reset_effects) {
        if (change.unlock) presenter.unlock_controls();
        if (change.clear_text) presenter.remove_all_text();
        fade_.clear();
        box_.clear();
        cam_.end();
        moves_ = {};
        reward_scroll_.clear();
        lua_mode_ = false;
        lightning_.clear();  // the effects and fog switches belong to the mode
        fog_master_ = fog_distance_ = true;
    }
    // #1014: a loaded game's fade and bars land once the check has run on the screen the save comes back to (the load's
    // screen change above cleared them).
    if (pending_ && mode.screen == restore_screen_) {
        restore(*pending_);
        pending_.reset();
    }
    // #998 (story_ui.hpp battle_start_overlay; retail 0x44bc90 once the mode's pre-start hold ends): a story-linked
    // battle's P10 Fade_On and P11 Letter_Box_On, before the battle's first tick (the load screen holds the sim), on top of
    // a loaded game's restored overlay as retail's [AutoSave] load does. Black stays until the script fades in.
    if (const auto start = transition.take_story(mode.battle, mode.screen == Screen::Battle)) {
        if (start->fade) fade_.on();
        if (start->letterbox) box_.on();
    }
}

// #1014 (retail's cinematic overlay is saved with the game, 0x44c120 / 0x44b770 [H]): the fade on the render clock, the
// bars on the overlay clock, each relative to its clock. [port] Retail's +0x83 byte (a 1 s fade-in from
// black; 0x28f590 sets it to !P10, docs/re/LINKED_BATTLE_START_OVERLAY.md) is not ported.
void StoryOverlay::write(ByteWriter& w, double now) const {
    fade_.write(w, now);
    box_.write(w, clock_.now());
}

void StoryOverlay::restore(const std::vector<uint8_t>& bytes) {
    ByteReader r(bytes);
    ScreenFade fade;
    ScreenLetterbox box;
    if (fade.read(r, now_) && box.read(r, clock_.now()) && r.done()) {
        fade_ = fade;
        box_ = box;
    } else {
        alamo::log::warnf("session", "the saved story fade / letterbox did not read; none restored");
    }
}

#ifdef ALAMO_SIM_HAVE_STORY
// One Lua presentation event (lua_presentation); the camera and screen ops only.
void StoryOverlay::script(const lua::PresentationEvent& e, const Scene& scene, const lua::PresentationLog* log) {
    using Op = lua::PresentationOp;
    const bool tactical = scene.tactical;
    const uint32_t frame = scene.frame;
    const auto& r = scene.resolve;
    switch (e.op) {
        case Op::PlayLightningEffect: {  // 4.2: the effect's name, then the end (param 2) and the start (param 3) point at the call
            std::vector<tactical::Vec3> pts;
            for (size_t i = 0; i + 3 < e.args.size(); ++i)
                if (e.args[i].kind == lua::PresentationArg::Kind::String && e.args[i].text == "@pos") {
                    pts.push_back({static_cast<float>(e.args[i + 1].number), static_cast<float>(e.args[i + 2].number), static_cast<float>(e.args[i + 3].number)});
                    i += 3;
                }
            if (pts.size() == 2 && !e.args.empty() && scene.battle) {
                const uint32_t f = scene.frame;
                uint32_t frames = kLightningFrames;
                if (const uint32_t end = log && e.block ? log->block_end(e.block) : 0u; end != 0)
                    frames = end == lua::kLightningNeverEnds ? lua::kLightningNeverEnds : (end > e.frame ? end - e.frame : 0u);
                const uint32_t to = frames >= lua::kLightningNeverEnds - f ? lua::kLightningNeverEnds : f + frames;
                lightning_.push_back({e.args[0].text, pts[1], pts[0], f, to});
            }
            break;
        }
        case Op::EnableFog:
            if (!e.args.empty()) fog_master_ = e.args[0].b;
            break;
        case Op::EnableDistanceFog:
            if (!e.args.empty()) fog_distance_ = e.args[0].b;
            break;
        case Op::FadeScreenOut: fade_.fade_out(number_or(e, 0, 0.5), now_); break;
        case Op::FadeScreenIn: fade_.fade_in(number_or(e, 0, 0.5), now_); break;
        case Op::FadeOn: fade_.on(); break;
        case Op::FadeOff: fade_.off(); break;
        case Op::LetterBoxIn: box_.bar_in(number_or(e, 0, 0.5), clock_.now()); break;
        case Op::LetterBoxOut: box_.bar_out(number_or(e, 0, 0.5), clock_.now()); break;
        case Op::LetterBoxOn: box_.on(); break;
        case Op::LetterBoxOff: box_.off(); break;
        case Op::StartCinematicMode: lua_mode_ = true; break;
        case Op::EndCinematicMode:  // §2.1: the bars go with it, and the controller ends
            lua_mode_ = false;
            box_.off();
            break;
        case Op::StartCinematicCamera:
            if (tactical) {
                scene.camera.release();
                cam_.start(scene.camera.pose(), frame);
            }
            break;
        case Op::EndCinematicCamera: cam_.end(); break;
        case Op::SetCinematicCameraKey:
        case Op::SetCinematicTargetKey:
        case Op::TransitionCinematicCameraKey:
        case Op::TransitionCinematicTargetKey: {
            ScriptKeyCall k;
            double seconds = 0.0;
            const bool transition = e.op == Op::TransitionCinematicCameraKey || e.op == Op::TransitionCinematicTargetKey;
            const bool camera = e.op == Op::SetCinematicCameraKey || e.op == Op::TransitionCinematicCameraKey;
            if (!cam_.active() || !key_call(e, transition, k, seconds)) break;
            if (transition) cam_.transition_key(camera, k, seconds, frame);
            else cam_.set_key(camera, k, frame);
            break;
        }
        case Op::TransitionToTacticalCamera:
            // 2.6: the RTS camera's zoom fraction snaps to 1.0 first (the second distance value; which end is [M], as Zoom_Camera)
            if (cam_.active() && tactical) scene.camera.zoom(std::nullopt, true);
            if (cam_.active()) cam_.to_tactical(scene.camera.pose(), number_or(e, 0, 1.0), frame, r);
            break;
        case Op::CinematicZoom:
            if (cam_.active()) cam_.zoom(number_or(e, 0, 1.0), number_or(e, 1, 1.0), frame, r);
            break;
        case Op::PointCameraAt: {  // instant: the RTS focus xy (z ignored)
            tactical::Vec3 p;
            if (tactical && resolved_position(e, p)) {
                moves_.scroll = false;
                scene.camera.center(p);
            }
            break;
        }
        case Op::ScrollCameraTo: {  // 10 world units per rendered frame towards the target, then follows an object; in the
                                    // Lua cinematic a key move instead (update)
            tactical::Vec3 p;
            if (tactical && resolved_position(e, p)) {
                moves_.scroll = true;
                moves_.target = p;
                moves_.follow_on_arrival = e.args.size() > 1 && e.args[1].kind == lua::PresentationArg::Kind::Object;
                moves_.follow_object = moves_.follow_on_arrival ? e.args[1].id : -1;
            }
            break;
        }
        case Op::CameraToFollow:
            moves_.follow_object = !e.args.empty() && e.args[0].kind == lua::PresentationArg::Kind::Object ? e.args[0].id : -1;
            moves_.following = moves_.follow_object >= 0;  // 0x44aef0: the id alone makes the camera follow
            if (moves_.following && tactical) {
                scene.camera.release();
            }
            break;
        case Op::RotateCameraBy:
        case Op::RotateCameraTo: {
            if (!tactical) break;
            const float yaw = std::fmod(std::fmod(scene.camera.yaw(), 360.0f) + 360.0f, 360.0f);
            float delta = static_cast<float>(number_or(e, 0, 0.0));
            if (e.op == Op::RotateCameraTo) {  // 0x543790: dir = parameter 3 > 0, true when absent or not a number
                const bool shortest = e.args.size() < 3 || e.args[2].kind != lua::PresentationArg::Kind::Number || e.args[2].number > 0.0;
                delta = rotate_to_delta(delta, yaw, shortest);
            }
            moves_.rotate = true;
            moves_.yaw0 = yaw;
            moves_.dyaw = delta;
            moves_.t0 = clock_.now();
            moves_.duration = std::max(0.0, number_or(e, 1, 0.0));
            break;
        }
        case Op::ZoomCamera: {  // f in [0, 1] between the camera's two distance limits; snap sets it at once
            if (!tactical) break;
            const float f = static_cast<float>(std::clamp(number_or(e, 0, 0.0), 0.0, 1.0));
            scene.camera.zoom(f, e.args.size() > 1 && truthy(e.args[1]));
            break;
        }
        default: break;
    }
}

#endif

void StoryOverlay::update(const Scene& scene) {
    box_.update(clock_.now());
    const bool frozen = clock_.frozen();  // 0x44bc90: a modal dialog holds the bars, scroll and rotation
    if (scene.tactical) {
        const auto& cam = scene.camera;
        // #998 (STORY_PRESENTATION_LUA 2.7): the Lua cinematic camera clears the FOW render option (0x49b1a0): no fog
        // overlay is drawn while it runs; the objects the fog hides stay hidden.
        scene.fog_hidden(cam_.active());
        if (moves_.scroll && !frozen && cam_.active()) {  // 0x44c7a0 in state 4: a key move (0x4aaae0)
            cam_.scroll_to(moves_.target, moves_.follow_on_arrival ? moves_.follow_object : -1, scene.frame);
            moves_.scroll = moves_.follow_on_arrival = false;
        }
        if (moves_.scroll && !frozen) {
            const tactical::Vec3 look = cam.look();
            tactical::Vec3 d = moves_.target - look;
            const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            if (len < 10.0f) {
                cam.center({moves_.target.x, moves_.target.y, look.z});
                moves_.scroll = false;
                if (moves_.follow_on_arrival) moves_.following = true;
            } else {
                cam.center({look.x + d.x / len * 10.0f, look.y + d.y / len * 10.0f, look.z});  // the xy part of 10 units along 3D
            }
        }
        if (moves_.following && moves_.follow_object >= 0) {
            ObjectFrame f;
            if (scene.resolve(moves_.follow_object, f)) cam.center(f.position);
            else moves_.following = false;
        }
        if (moves_.rotate && !frozen) {
            const double t = moves_.duration > 0.0 ? std::clamp((clock_.now() - moves_.t0) / moves_.duration, 0.0, 1.0) : 1.0;
            float yaw = moves_.yaw0 + moves_.dyaw * static_cast<float>(t);
            yaw = std::fmod(std::fmod(yaw, 360.0f) + 360.0f, 360.0f);
            cam.turn(yaw);
            if (t >= 1.0) moves_.rotate = false;
        }
    }
    if (scene.commands) scene.commands(scene);
    if (tactical::Vec3 at; reward_scroll_.step(scene.seconds, at) && (scene.tactical || scene.galactic)) scene.camera.center(at);
    if (scene.tactical) {
        std::erase_if(lightning_, [&](const Lightning& bolt) { return scene.frame >= bolt.to; });
        if (scene.effects) scene.effects(lightning_, fog_master_, fog_distance_);
    }
}

void StoryOverlay::reward_position(const Scene& scene, tactical::Vec3 target, bool scroll) {
    if (!scroll) reward_scroll_.clear();
    if (!scene.tactical && !scene.galactic) return;
    if (scroll) reward_scroll_.start(scene.camera.look(), target, scene.seconds);
    else scene.camera.center(target);
}

}  // namespace alamo::game
