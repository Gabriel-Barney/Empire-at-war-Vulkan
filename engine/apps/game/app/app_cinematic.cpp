// alamo_game App: the in-game cinematic camera of a battle - the tactical super weapon's firing shot and the
// explosion shake it carries (legacy docs/re/TSW_PLANET_DESTROY.md §11; the math is battle_fx.hpp), and the battle cam
// (#462, docs/re/BATTLE_CAM.md; battle_cam.hpp): Movie Mode, Cinematic View and b_camera_t.
//
// Presentation only. The shot starts on the Fire cue (BattleRecords::special_weapon_events, read after the tick), runs on
// the tactical frame count (stops while paused, 30 Hz steps), and only overrides what is drawn and heard: the RTS camera
// controller is saved at the start and restored at the end, the HUD and the cursor are hidden, mouse input is swallowed
// or ends the shot. Nothing here is written into the sim; the shake's NoiseOffset draws come from camera_.rng (unsynced).
//
// Also the main menu's attract demo (OI host: the idle timer, the demo map cycle and its camera; moved from
// app_session.cpp).
#include "game_app.hpp"
#include "alamo/objects/type_fields.hpp"
#include "alamo/ui/hotkeys.hpp"

namespace alamo_game_app {

namespace {
constexpr const char* kStationMarker = "Space Station Position";  // MARKERS.XML (Behavior MARKER)
}

// Fire (0x42a200) -> 0x2ccf30 -> 0x4a5ef0(controller, mode, TSW, dummy, 1) + cinematic mode on (0x49b1a0).
void App::tsw_shot_begin(const TswCue& c, const sim::BattleReadView& b, const objects::ObjectStore& st) {
    // [port] In_Game_Cinematics false: no shot (the original would hold it at frame 0 until input ends it [L]).
    if (!camera_.enabled || !bview_.active()) return;
    if (c.target == objects::kNoObjectId) return;  // 0x4a5ef0 fails without a dummy: no camera move at all
    const objects::ObjectHandle dh = st.find(c.target);
    if (!st.exists(dh)) return;
    if (cine().shot.active()) tsw_shot_end();  // a running shot is stopped first (0x2cbb80)
    if (cine().cam.active()) {                 // and so is the battle cam (#462)
        cine().cam.stop();
        battle_cam_sync();
    }
    TswShotInputs in;
    in.tsw_position = c.position;
    const auto dp = st.position(dh);
    in.dummy_position = {dp.x, dp.y, dp.z};
    const ui::Vec3 e = shot_half_extents(c.type);
    in.half_extents = e;
    in.z_adjust = shot_z_adjust(c.type);
    // M: the first `Space Station Position` marker of the store query 0x2a9ff0(store, 0x11) [M: the marker list; here
    // the primary store's objects of that type, creation order].
    if (const objects::TypeIndex mt = data_.types.resolve_name(kStationMarker); mt != objects::kNone)
        for (const objects::ObjectHandle h : st.find_all_of_type(mt))
            if (st.alive(h)) {
                const auto mp = st.position(h);
                in.have_station = true;
                in.station_position = {mp.x, mp.y, mp.z};
                break;
            }
    cine().shot.begin(in, b.frame(), controls_.world.mouse_x(), controls_.world.mouse_y());
    cine().tsw = c.object;
    cine().clock = 0;
    ++camera_.shots;
    // Cinematic mode on: the mode camera saved once (restored with its projection at the end; the shot's own near / far
    // planes are applied to the drawn params, TswFiringShot::kNearPlane / kFarPlane); HUD and cursor hidden
    // (cinematic_hides_*); FS +0x37 (30 ticks/s, pacing only); the letterbox slides in. [L] the two toggles 0x13ecc0 /
    // 0x48a3a0 and the counter 0x140b2c198 have no known role: not modelled.
    cine().saved_camera.save_once(bview_.camera());
    set_presentation_rate_lock(true);
    cine().letterbox.slide_in();
    std::printf("cinematic: TSW firing shot (tsw %u, tick %u, E %.1f %.1f %.1f, station marker %s)\n", static_cast<unsigned>(c.object),
                b.frame(), static_cast<double>(e.x), static_cast<double>(e.y), static_cast<double>(e.z), in.have_station ? "yes" : "no");
}

// TSW state 9: 0x2cdbb0(controller, dummy, the chosen Death_Explosions type, fixed = 1).
void App::tsw_shake(const TswCue& c, const sim::BattleReadView& b) {
    // §11.1 gate (cinematic_shake): only while the cinematic runs (a battle = land / space mode).
    const objects::TypeIndex ex = tsw_explosion_type(data_.types, c.type, c.pick);
    if (ex == objects::kNone) return;  // no Death_Explosions entry: no explosion, no shake (§11.3)
    if (cinematic_shake(cine().shake, cine().shot.active(), true, explosion_jitter_factor(data_.types, ex), kTswShakeDistance,
                        cine().shot.clock(b.frame()), camera_.rng))
        ++camera_.shakes;
}

// The shot timer ran out, input skipped it, or a new Fire replaces it: End_Cinematic_Mode (0x49b5c0: shake trackers
// freed, HUD / cursor / rate lock back, the saved mode camera restored) and 0x2cbb80 (letterbox out).
// [L] the end-of-shot chain (combat / list / interesting-object shots, held by Tab) is the attract demo's: not modelled,
// a normal battle is expected to find nothing there (probe).
void App::tsw_shot_end() {
    if (!cine().shot.active()) return;
    std::printf("cinematic: TSW firing shot ended at shot frame %d\n", static_cast<int>(cine().clock));
    cine().shot.end();
    cine().shake.reset();
    if (bview_.active()) {
        cine().saved_camera.restore(bview_.camera());
        apply_camera_tuning();  // keep current Tactical 360 / chord_orbit options if changed while saved
    }
    cine().saved_camera.drop();
    set_presentation_rate_lock(false);
    // [port][L] mode +0x98 (slide out over 0.5 s scaled by how far it is in, else removed at once) is unknown: slide out.
    cine().letterbox.slide_out();
    cine().tsw = objects::kNoObjectId;
}

void App::cinematic_reset() {
    engine_loop_to(objects::kNoObjectId);
    cine() = CinematicView{};
    set_presentation_rate_lock(false);
}

void App::cinematic_step() {
    cine().letterbox.update(dt_);
    if (cine().entry_left > 0.0) {  // #1490: space battle opening letterboxed fly-in
        cine().entry_left -= dt_;
        if (cine().entry_left <= 0.0 || screen() != Screen::Battle || story_.camera().active() || cine().shot.active()) {
            cine().entry_left = 0.0;
            if (!cine().shot.active() && !cine().cam.active()) cine().letterbox.slide_out();
        }
    }
    if (screen() == Screen::Battle) glory_death_path();  // #572: every frame, so a clone counts once, as it appears
    if (cine().cam.active()) battle_cam_step();
    if (!cine().shot.active()) return;
    if (!bview_.active()) {
        cinematic_reset();
        return;
    }
    const uint32_t f = static_cast<uint32_t>(published_battle_tick());
    if (cine().shot.expired(f)) {  // the shot timer (765 frames)
        ++camera_.completed;
        tsw_shot_end();
        return;
    }
    cine().clock = cine().shot.clock(f);
}

// after the frame's Lua ops (lua_presentation) - the hand-over timer on the battle frame, the scripts' lock
// (Lock_Controls on, cinematic camera or mode on) for the P11 block. No battle: nothing held.
std::optional<game::StoryOverlay::Link> App::story_link() {
    if (!session_) {
        const auto* live = game::live_session_host_ptr(session_ui_.live_sim);
        if (!live || !live->in_battle() || !bview_.active()) return std::nullopt;
        const auto& st = session_ui_.live_story.state;
        return game::StoryOverlay::Link{static_cast<uint32_t>(st.battle_frame),
                                        st.controls_locked || st.cinematic_mode || st.cinematic_camera};
    }
    const auto b = sim::live_battle_view(battle());
    if (!b) return std::nullopt;
    bool locked = false;
#ifdef ALAMO_SIM_HAVE_STORY
    if (sim::StorySession* story = session_->host().story())
        if (const lua::PresentationLog* log = story->presentation()) {
            const lua::PresentationState& ps = log->state();
            locked = ps.controls_locked || ps.cinematic_mode || ps.camera == lua::CameraMode::Cinematic;
        }
#endif
    return game::StoryOverlay::Link{b->frame(), locked};
}

// 0x2cc3e0 (no GUI dialog has the focus): the controller is offered the mouse events before the HUD and the world and
// consumes them. A move within 1/20 of the screen of the previous cursor is swallowed (#564: the baseline follows the
// cursor); a larger one or any button / wheel event ends the shot at once. [M] the event codes 2, 4, 5, 7, 8, 10, 12 = button / wheel events. Keys are not consumed.
void App::cinematic_input(ui::InputFrame& raw) {
    if (cine().entry_left > 0.0 && !ui_.gui.has_focus()) {  // #1490: click / Space / Esc skips the entry fly-in
        const bool skip = raw.buttons_pressed != 0 || raw.keys_pressed.test(ui::vk::kSpace) || raw.keys_pressed.test(ui::vk::kEscape);
        raw.buttons_pressed = raw.buttons_released = raw.buttons_down = 0;
        raw.wheel = 0.0f;
        if (skip) {
            raw.keys_pressed.set(ui::vk::kSpace, false);
            raw.keys_pressed.set(ui::vk::kEscape, false);
            cine().entry_left = 0.0;
            cine().letterbox.slide_out();
        }
        return;
    }
    battle_cam_input(raw);
    if (!cine().shot.active() || ui_.gui.has_focus()) return;
    const bool button = raw.buttons_pressed != 0 || raw.buttons_released != 0 || raw.wheel != 0.0f;
    const bool cancel = cine().shot.input_cancels(raw.mouse_x, raw.mouse_y, raw.width, raw.height, button);
    raw.buttons_pressed = raw.buttons_released = raw.buttons_down = 0;
    raw.wheel = 0.0f;
    if (cancel) {
        ++camera_.skipped;
        tsw_shot_end();
    }
}

// End of 0x49cd00: the keyframed eye / look at the shot clock (attached keys on the TSW's drawn transform), the shake,
// the shot's near / far planes; FOV stays the mode camera's (no FOV keys).
bool App::cinematic_camera(ui::CameraParams& cp) {
    if (story_camera_view(cp)) return true;  // the story script's cinematic camera (Start_Cinematic_Camera)
    if (!cine().shot.active()) {
        if (battle_cam_camera(cp)) return true;
        if (cine().entry_left <= 0.0) return false;
        ObjectFrame ship;
        if (cine().entry_ship != objects::kNoObjectId) (void)drawn_object(cine().entry_ship, &ship);
        return cine().apply_entry(cp, ship.valid ? &ship.position : nullptr);
    }
    ObjectFrame f;
    (void)drawn_object(cine().tsw, &f);
    const int32_t c = cine().clock;
    const ui::Vec3 pos = cine().shot.eye(c, f), look = cine().shot.look(c, f);
    const CinematicPose p = apply_shake(pos, look, 0.0f, cine().shake, c);  // no roll keys
    cp.eye = p.eye;
    cp.target = p.look;
    cp.up = p.up;
    cp.roll = p.roll_deg * (3.14159265358979f / 180.0f);
    const ui::Vec3 d = p.eye - p.look;
    const float dist = std::sqrt(tactical::dot(d, d));
    if (dist > 0.0f) {  // the orbit form of the same view (render_bridge uses it when up is +Z)
        cp.distance = dist;
        cp.orbit_yaw = std::atan2(d.y, d.x);
        cp.orbit_pitch = std::asin(std::clamp(d.z / dist, -1.0f, 1.0f));
    }
    cp.znear = TswFiringShot::kNearPlane;
    cp.zfar = TswFiringShot::kFarPlane;
    return true;
}

// ---- shared shot inputs ----------------------------------------------------------------------------------------------
static const render::SnapshotObject* camera_object(std::span<const render::SnapshotObject> objs, objects::ObjectId id, ObjectFrame* frame) {
    const auto it = std::lower_bound(objs.begin(), objs.end(), id,
                                     [](const render::SnapshotObject& o, objects::ObjectId v) { return o.id < v; });
    if (it == objs.end() || it->id != id) return nullptr;
    if (frame) {
        const assets::Mat3x4 m = render::object_transform(*it, 1.0f);  // rotation + translation (E carries the scale) [M]
        frame->valid = true;
        frame->position = {m.m[0][3], m.m[1][3], m.m[2][3]};
        for (int j = 0; j < 3; ++j) frame->axis[j] = {m.m[0][j], m.m[1][j], m.m[2][j]};
    }
    return &*it;
}

const render::SnapshotObject* App::drawn_object(objects::ObjectId id, ObjectFrame* frame) const {
    return camera_object(bview_.frame().objects, id, frame);
}

// E: [M] the render model's box (model path; the world AABB 0x3982b0 without a model) x Scale_Factor. [port] no model
// loaded yet: a cube of the drawn sphere radius, else 200.
ui::Vec3 App::shot_half_extents(objects::TypeIndex type) {
    ui::Vec3 e = bview_.type_half_extents(type);
    if (!(e.x > 0.0f) || !(e.y > 0.0f) || !(e.z > 0.0f)) {
        const float r = bview_.type_radius(type);
        const float h = r > 0.0f ? r : 200.0f;
        e = {h, h, h};
    }
    return e;
}

// Ranged_Target_Z_Adjust (type +0x4dc), constructor default 6.0: 0x49d640 adds it to every attached key's z.
float App::shot_z_adjust(objects::TypeIndex type) const {
    static const uint32_t f = objects::find_type_field("Ranged_Target_Z_Adjust");
    const objects::FieldValue* v = f != 0xFFFFFFFFu ? data_.types.value(type, f) : nullptr;
    return v ? v->f : 6.0f;
}

// ---- #462 the battle cam (docs/re/BATTLE_CAM.md) ------------------------------------------------------------------------
namespace {
// The land clash list as the battle cam walks it (land mode +0x3f8). [port] The melee clashes, then the action clashes,
// in start order; a clash is known by its kind and first participant. Its participants: the two heroes, or the
// action's objects.
struct ClashEntry {
    uint64_t key;
    std::vector<objects::ObjectId> who;
};
std::vector<ClashEntry> clash_list(const sim::BattleReadView& v) {
    std::vector<ClashEntry> list;
    for (const auto& c : v.hero_clashes()) list.push_back({(uint64_t{1} << 32) | static_cast<uint32_t>(c.hero1), {c.hero1, c.hero2}});
    for (const auto& c : v.hero_action_clashes())
        if (!c.objects.empty()) list.push_back({(uint64_t{2} << 32) | static_cast<uint32_t>(c.objects.front()), c.objects});
    return list;
}
bool modifier_key(uint32_t k) { return k == ui::vk::kShift || k == ui::vk::kControl || k == ui::vk::kAlt || (k >= 0xA0u && k <= 0xA5u); }
}  // namespace

BattleCamGates App::battle_cam_gates() const {
    BattleCamGates g;
    g.in_game_cinematics = camera_.enabled;
    if (const auto panels = galactic_panels()) g.combat_cinematic = panels->advisor.story_gates.combat_cinematic;
    g.controls_locked = story_controls_locked();
    g.space = bview_.space();
    return g;
}

BattleCamPicks App::battle_cam_picks() {
    BattleCamPicks p;
    // 0x4a6790: the local player's first selected object (it must belong to the local player), or the framed one.
    p.view = [this](uint32_t target, uint32_t& id, ui::Vec3& half_extents) {
        const auto& sel = session_ui_.orders.selection();
        if (target == 0 && sel.empty()) return false;
        const render::SnapshotObject* o = drawn_object(static_cast<objects::ObjectId>(target != 0 ? target : sel.front()), nullptr);
        if (!o || o->owner != local_player()) return false;
        id = static_cast<uint32_t>(o->id);
        half_extents = shot_half_extents(o->type);
        return true;
    };
    // 0x4a4ac0 on the land clash list (clash_list).
    p.clash = [this](uint64_t after, BattleCamShot& out) {
        const auto b = sim::live_battle_view(battle());
        if (!b || bview_.space()) return false;  // space and galactic have no clash list (vf +0x210 = null)
        const std::vector<ClashEntry> list = clash_list(*b);
        if (list.empty()) return false;
        size_t pick = 0;
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].key == after) {
                if (list.size() == 1) return false;  // never the same clash again
                pick = (i + 1) % list.size();
                break;
            }
        for (const objects::ObjectId id : list[pick].who) {
            const render::SnapshotObject* o = drawn_object(id, nullptr);
            // (+0x3a0 & 2) == 0 [L: not dying]: the drawn object is not dying nor a death clone.
            if (!o || o->owner != local_player() || (o->flags & (render::kSnapDying | render::kSnapDeathClone)) != 0) continue;
            out = hero_clash_shot(static_cast<uint32_t>(o->id), list[pick].key, shot_half_extents(o->type), bview_.space(), camera_.rng.range(0, 1) != 0);
            return true;
        }
        return false;  // no participant of the local player
    };
    p.interesting = [this](bool first, BattleCamShot& out) { return interesting_object_shot(first, out); };
    // #563 0x49f370: the local player's land bombing run (the sim's presentation query).
    p.bombing_run = [this](BattleCamShot& out) {
        const auto b = sim::live_battle_view(battle());
        if (!b || bview_.space()) return false;  // mode type 1 only
        sim::presentation::BombingRunCamera c;
        if (!b->bombing_run_camera(local_player(), c)) return false;
        BombingRunView v;
        v.bomber = static_cast<uint32_t>(c.bomber);
        v.target = static_cast<uint32_t>(c.marker);
        v.bomber_at = {c.bomber_at.x, c.bomber_at.y, c.bomber_at.z};
        v.target_at = {c.marker_at.x, c.marker_at.y, c.marker_at.z};
        v.speed = c.speed;
        v.range = c.range;
        return bombing_run_shot(v, camera_.rng, out);
    };
    return p;
}

// #568 0x2cd930 / 0x2cd0d0 / 0x4a53f0 (docs/re/BATTLE_CAM.md "The interesting-object shot"): the pick reads the drawn
// objects and the sim (presentation only), then the template is built on the picked object's drawn transform.
// [port] Readings of retail's object fields: "in the world, not hidden" = drawn, not dying or contained; "a model" =
// drawable; "may follow" (+0x3a0 & 0x40 clear) = drawn and not gone; fogged = hidden from the local player (FOW); the
// selection is its drawn objects of the local player; the ObjBox and the ModelBox are one box (shot_half_extents);
// health = the drawn health; speed = the movement's current speed; power = the type's AI_Combat_Power (a FLEET's
// members are not summed); the target count leaves out the hardpoints' targets. #571: a hardpoint is live when it is
// not destroyed (CombatSystem::hardpoint_destroyed), and its target (0x3856a0 [M]: CombatSystem::hardpoint_target) must
// be drawn with a model; the hardpoint shot's target gate reads "not fogged or hidden" as drawn, not fog-hidden and not
// gone, and the fade as the drawn fade.
bool App::interesting_object_shot(bool first, BattleCamShot& out) {
    const sim::TacticalBattle* b = battle();
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    if (!b || !tm || !bview_.active()) return false;
    const sim::LiveBattleReadView rv(*b);  // #811
    const objects::ObjectStore& st = tm->primary();
    const bool space = bview_.space();
    constexpr uint8_t kGone = render::kSnapDying | render::kSnapDeathClone | render::kSnapCorpse | render::kSnapContained;
    namespace beh = objects::beh;
    const auto has = [&st](objects::ObjectId id, objects::BehaviorTypeId bt) {
        const objects::ObjectHandle h = st.find(id);
        return st.alive(h) && st.has_behavior(h, bt);
    };
    const auto flying = [&rv](objects::TypeIndex t) {  // FlyingLocomotorBehaviorClass: the mode's locomotor token
        return ascii_iequals(rv.locomotor_token(static_cast<uint32_t>(t)), "FLYING_LOCOMOTOR");
    };
    const objects::EnumConverter& cats = data_.types.enums().get(objects::EnumId::GameObjectCategory);
    const uint64_t wall = static_cast<uint64_t>(cats.lookup("Wall").value_or(0x800000));
    InterestingWorld w;
    w.weights = driver_.saliency;
    for (const uint32_t id : session_ui_.orders.selection())
        if (const render::SnapshotObject* o = drawn_object(static_cast<objects::ObjectId>(id), nullptr); o && o->owner == local_player())
            w.selection.push_back(id);
    w.type_of = [this](uint32_t id) {
        const render::SnapshotObject* o = drawn_object(static_cast<objects::ObjectId>(id), nullptr);
        return o && (o->flags & kGone) == 0 ? static_cast<int32_t>(o->type) : -1;
    };
    w.may_follow = [this](uint32_t id) {
        const render::SnapshotObject* o = drawn_object(static_cast<objects::ObjectId>(id), nullptr);
        return o && (o->flags & kGone) == 0;
    };
    // #571: the hardpoint's target as 0x3856a0 returns it: drawn, with a model.
    const auto hardpoint_target = [this, rv](uint32_t id, uint32_t hp) -> uint32_t {
        const objects::ObjectId t = rv.hardpoint_target(static_cast<objects::ObjectId>(id), hp);
        const render::SnapshotObject* o = t != objects::kNoObjectId ? drawn_object(t, nullptr) : nullptr;
        return o && (o->flags & render::kSnapDrawable) != 0 ? static_cast<uint32_t>(t) : 0u;
    };
    w.hardpoint_count = [rv](uint32_t id) { return rv.hardpoint_count(static_cast<objects::ObjectId>(id)); };
    w.hardpoint_ready = [rv, &hardpoint_target](uint32_t id, uint32_t hp) {
        return !rv.hardpoint_destroyed(static_cast<objects::ObjectId>(id), hp) && hardpoint_target(id, hp) != 0;
    };
    w.target = [this, rv, &has](uint32_t id) -> uint32_t {
        const objects::ObjectId t = rv.current_target(static_cast<objects::ObjectId>(id));
        const render::SnapshotObject* o = t != objects::kNoObjectId ? drawn_object(t, nullptr) : nullptr;
        if (!o || (o->flags & (kGone | render::kSnapFogHidden)) != 0 || (o->flags & render::kSnapDrawable) == 0) return 0;
        if (has(t, beh::Team) || has(t, beh::Transport)) return 0;
        return static_cast<uint32_t>(t);
    };
    // Step C: every drawn mobile object (any owner) with a model that is not a wall, not flying on land, not fogged.
    const std::vector<render::SnapshotObject>& objs = bview_.frame().objects;
    std::vector<const render::SnapshotObject*> step_c;
    for (const render::SnapshotObject& o : objs) {
        if ((o.flags & render::kSnapFogHidden) != 0 || (o.flags & render::kSnapDrawable) == 0 || !has(o.id, beh::Locomotor)) continue;
        if ((data_.types.get_mask(o.type, "CategoryMask") & wall) != 0) continue;
        if (!space && flying(o.type)) continue;
        step_c.push_back(&o);
    }
    // Step D, pass 2: faded in, in the world, not a TEAM or TRANSPORT. Pass 1's target counts run over step C's list.
    SaliencyTargets targets(SaliencyTargets::SelfTargets::Count);
    const auto cand = targets.candidates(step_c, [&](int32_t id) { return rv.current_target(id); }, [&](const render::SnapshotObject& o) {
        return (o.flags & kGone) == 0 && o.fade >= 0.9f && !has(o.id, beh::Team) && !has(o.id, beh::Transport);
    });
    for (const render::SnapshotObject* o : cand) {
        const ui::Vec3 e = shot_half_extents(o->type);
        w.candidate_ids.push_back(static_cast<uint32_t>(o->id));
        w.candidate_types.push_back(static_cast<int32_t>(o->type));
        w.candidate_features.push_back(saliency_features(*o, tactical::dot(e, e), targets, rv));
    }
    if (!interesting_pick(cine().interesting, first, w, camera_.rng)) return false;
    ObjectFrame frame;
    const render::SnapshotObject* o = drawn_object(static_cast<objects::ObjectId>(cine().interesting.current), &frame);
    if (!o) return false;
    InterestingObject io;
    io.id = static_cast<uint32_t>(o->id);
    io.category = data_.types.get_mask(o->type, "CategoryMask");
    io.locomotor = has(o->id, beh::Locomotor);
    io.flying = flying(o->type);
    io.model = (o->flags & render::kSnapDrawable) != 0;
    io.half_extents = shot_half_extents(o->type);
    io.frame = frame;
    io.type_name = data_.types.name(o->type);
    // #570 0x397a40(obj, 0): the current target, any drawn object (the attack run and the structure shot read it).
    if (const objects::ObjectId t = rv.current_target(o->id); t != objects::kNoObjectId) {
        ObjectFrame tf;
        if (const render::SnapshotObject* to = drawn_object(t, &tf)) {
            io.combat_target.id = static_cast<uint32_t>(t);
            io.combat_target.model = (to->flags & render::kSnapDrawable) != 0;
            io.combat_target.half_extents = shot_half_extents(to->type);
            io.combat_target.frame = tf;
        }
    }
    // #571 the dispatcher's step 3 (0x4a53f0): the drawn hardpoint's target now, then the template's gates on it.
    io.hardpoint = cine().interesting.hardpoint;
    if (io.hardpoint >= 0)
        if (const uint32_t t = hardpoint_target(io.id, static_cast<uint32_t>(io.hardpoint)); t != 0) {
            const render::SnapshotObject* to = drawn_object(static_cast<objects::ObjectId>(t), nullptr);
            io.hardpoint_target = t;
            io.hardpoint_target_shown =
                to && (to->flags & (kGone | render::kSnapFogHidden)) == 0 && to->fade >= 0.75f;  // 0x4a48ae: fade >= 0.75
        }
    InterestingCategories c;
    c.fighter = static_cast<uint64_t>(cats.lookup("Fighter").value_or(0x1));
    c.bomber = static_cast<uint64_t>(cats.lookup("Bomber").value_or(0x2));
    c.frigate = static_cast<uint64_t>(cats.lookup("Frigate").value_or(0x10));
    c.corvette = static_cast<uint64_t>(cats.lookup("Corvette").value_or(0x8));
    c.infantry = static_cast<uint64_t>(cats.lookup("Infantry").value_or(0x80));
    c.vehicle = static_cast<uint64_t>(cats.lookup("Vehicle").value_or(0x100));
    io.glory_files = glory_files(o->type);  // #572 step 1
    std::printf("Start_Interesting_Object_Cinematic: Type %.*s\n", static_cast<int>(io.type_name.size()), io.type_name.data());
    return interesting_shot(io, space, c, camera_.rng, out, glory_loader());
}

// #572 (type +0x21b8 / +0x21c0, a list of strings [H]; glory_file_names splits the entries).
std::vector<std::string> App::glory_files(objects::TypeIndex t) const {
    if (t == objects::kNone || t >= data_.types.size()) return {};
    return glory_file_names(data_.types.get_list(t, "Glory_Cinematics"));
}

// #572 0x4a3b40 [H]: .\Data\Art\Cinematics\ + the name as written (the .tec is in it), through the file system
// (cinematics.meg in the shipped game); logs "Init_Glory_Cinematics - %s" once the file opened.
GloryLoader App::glory_loader() const {
    return [this](std::string_view name, GloryCinematic& out) {
        if (!data_.files) return false;
        const std::string path = glory_file_path(name);
        std::vector<uint8_t> bytes;
        if (!data_.files->read(path, bytes)) return false;
        std::printf("Init_Glory_Cinematics - %s\n", path.c_str());
        return parse_glory_cinematic(bytes, out);
    };
}

// #572 0x39bdb0 -> 0x2cc940 [H]: a death clone appears (the object's death) while the battle cam runs (state 3), at
// most one glory shot every FPS x 5 frames, and its type has Glory_Cinematics: the running shot stops, one file is
// drawn and loaded; a loaded one plays on the clone (+0x360 = the clone), a failed one leaves the cam stopped. [port]
// (tier 1, presentation) A clone counts once, as it first shows in the drawn frame; the +0x34c and DAT_140b15490
// gates, the cursor re-baseline and +0x34a are not modelled; the first glory shot of a battle is not gated (+0x3a0's
// start value is not traced [M]).
void App::glory_death_path() {
    if (!bview_.active()) return;
    const uint32_t f = static_cast<uint32_t>(published_battle_tick());
    for (const render::SnapshotObject& o : bview_.frame().objects) {
        if ((o.flags & render::kSnapDeathClone) == 0 || !cine().glory_seen.insert(o.id).second) continue;
        if (cine().cam.state() != BattleCam::State::Movie) continue;
        if (cine().glory_any && f - cine().glory_frame < static_cast<uint32_t>(5 * kCinematicFps)) continue;
        const std::vector<std::string> files = glory_files(o.type);
        if (files.empty()) continue;
        ObjectFrame frame;
        (void)drawn_object(o.id, &frame);
        InterestingObject io;
        io.id = static_cast<uint32_t>(o.id);
        io.model = (o.flags & render::kSnapDrawable) != 0;
        io.half_extents = shot_half_extents(o.type);
        io.frame = frame;
        io.type_name = data_.types.name(o.type);
        GloryCinematic g;
        const bool ok = glory_pick(files, camera_.rng, glory_loader(), g);
        cine().cam.death_glory(ok ? std::optional<BattleCamShot>(glory_shot(io, g)) : std::nullopt);
        if (ok) {
            cine().interesting.current = static_cast<uint32_t>(o.id);
            cine().glory_frame = f;
            cine().glory_any = true;
        }
        battle_cam_sync();
        return;
    }
}

// Cinematic mode on (0x49b1a0: the mode camera saved once, HUD and cursor hidden, FS +0x37) and the letterbox (0x44b550,
// 0.5 s) when the battle cam starts; 0x2cbb80 and End_Cinematic_Mode when it stops; a new shot restarts the clock.
void App::battle_cam_sync() {
    const bool on = cine().cam.active();
    if (on && !cine().cam_on) {
        if (cine().shot.active()) tsw_shot_end();
        cine().saved_camera.save_once(bview_.camera());
        set_presentation_rate_lock(true);
        cine().letterbox.slide_in();
        std::printf("cinematic: battle cam on (state %d)\n", static_cast<int>(cine().cam.state()));
    } else if (!on && cine().cam_on) {
        if (bview_.active()) {
        cine().saved_camera.restore(bview_.camera());
        apply_camera_tuning();  // keep current Tactical 360 / chord_orbit options if changed while saved
    }
        cine().saved_camera.drop();
        cine().shake.reset();  // End_Cinematic_Mode frees the trackers (the handheld noise)
        engine_loop_to(objects::kNoObjectId);
        set_presentation_rate_lock(false);
        cine().letterbox.slide_out();
        cine().interesting.current = 0;  // End_Cinematic_Mode clears +0x360 [H]; +0x368 / +0x370 are kept [M]
        std::printf("cinematic: battle cam off\n");
    }
    cine().cam_on = on;
    if (on && cine().cam.serial() != cine().cam_serial) {
        cine().cam_serial = cine().cam.serial();
        const auto b = sim::live_battle_view(battle());
        cine().cam_start = b ? b->frame() : 0;
        cine().cam_clock = 0;
        cine().clearance_z.reset();
        cine().flyby = {};
        cine().flyby_up = {};
        // #564 0x4ab780: the handheld noise restarts with each shot (every tracker cleared first), at shot clock 0.
        cine().shake.reset();  // 0x4a7a90: every shot start clears the trackers
        if (const BattleCamShot& s = cine().cam.shot(); s.handheld)
            (void)cine().shake.start(handheld_shake(s.handheld_frames), 0, s.handheld_frames);
        for (const GloryShake& k : cine().cam.shot().shakes)  // #572 0x49fd70: a glory file's shake keys
            (void)cine().shake.start(glory_shake_effect(k), k.start, k.duration);
        if (cine().cam.shot().engine_loop)  // +0x318: off on the old, on on the new (#563: the bombing run leaves it)
            engine_loop_to(static_cast<objects::ObjectId>(cine().cam.shot().target));
    }
}

// 0x3a7bb0(old, 0) then 0x3a7bb0(new, 1). [port] A squadron member would use its team's type in retail; the shots here
// frame heroes and selected units with their own type.
void App::engine_loop_to(objects::ObjectId id) {
    if (id == cine().engine_object) return;  // 0x4a4ac0 / 0x4a6790 move it only to a different object
    if (cine().engine_object != objects::kNoObjectId) {
        // The off call's gate (not dying): a gone or dying object only has its loop stopped, without the ambient one-shot.
        const render::SnapshotObject* o = drawn_object(cine().engine_object, nullptr);
        const bool live = o && (o->flags & (render::kSnapDying | render::kSnapDeathClone)) == 0;
        (void)audio_.cinematic_engine_loop(data_.types, cine().engine_type, static_cast<uint64_t>(cine().engine_object),
                                           live ? o->position : alamo::Vec3{}, false, live);
    }
    cine().engine_object = objects::kNoObjectId;
    cine().engine_type = objects::kNone;
    if (id == objects::kNoObjectId) return;
    const render::SnapshotObject* o = drawn_object(id, nullptr);
    if (!o || (o->flags & (render::kSnapDying | render::kSnapDeathClone)) != 0) return;  // not dying (+0x3a0 & 2)
    cine().engine_object = id;
    cine().engine_type = o->type;
    std::printf("cinematic: starting cinematic engine loop on object %u\n", static_cast<unsigned>(id));
    (void)audio_.cinematic_engine_loop(data_.types, o->type, static_cast<uint64_t>(id), o->position, true);
}

// 0x2cbd00 / 0x2cc080 / 0x2cc3e0 (no GUI dialog with the focus, a battle view, no TSW shot): the keys map to their
// hotkey slot first (0x2127f0); a swallowed key stays hidden from the rest of the frame until it is released.
void App::battle_cam_input(ui::InputFrame& raw) {
    const ui::KeySet down = raw.keys_down;
    for (uint32_t k = 0; k < 256; ++k)
        if (camera_.cam_swallowed.test(k)) {
            if (down.test(k)) {
                raw.keys_down.set(k, false);
                raw.keys_pressed.set(k, false);
            } else {
                camera_.cam_swallowed.set(k, false);
            }
        }
    const ui::KeySet prev = camera_.cam_prev_down;
    camera_.cam_prev_down = down;
    // #2045: dedicated play too (no live battle: the land clash pick finds nothing, the other picks read the snapshot)
    const bool sim_ok = session_ ? battle() != nullptr : game::live_session_host_ptr(session_ui_.live_sim) != nullptr;
    if (screen() != Screen::Battle || !sim_ok || !bview_.active() || ui_.gui.has_focus() || cine().shot.active() ||
        session_ui_.panels.rename.active())  // the rename prompt takes the keyboard
        return;
    const BattleCamGates g = battle_cam_gates();
    const BattleCamPicks p = battle_cam_picks();
    const bool shift = down.test(ui::vk::kShift), ctrl = down.test(ui::vk::kControl), alt = down.test(ui::vk::kAlt);
    const auto slot = [&](uint32_t k) { return ui_.hotkeys.slot_for(k, shift, ctrl, alt); };
    // [port] Tactical 360: CameraFocusSelection (default Ctrl + Space, #1544) frames & follows the selection. Latch its
    // key on press so releasing its modifier slightly before the key never launches MovieMode on key-up if both share a key.
    const ui::HotkeyBinding focus_b = ui_.hotkeys.binding(ui::hk::kCameraFocusSelection);
    const bool focus_matched = focus_b.key >= 0 && raw.keys_pressed.test(static_cast<uint32_t>(focus_b.key)) &&
                               slot(static_cast<uint32_t>(focus_b.key)) == ui::hk::kCameraFocusSelection;
    if (cine().space_focus_latch.on_focus_press(bview_.camera().tactical360(), cine().cam.active(),
                                          focus_matched ? focus_b.key : -1)) {
        cine().focus_selection_requested = true;
        raw.keys_pressed.set(static_cast<uint32_t>(focus_b.key), false);
    }
    for (uint32_t k = 0; k < 256; ++k) {
        if (!raw.keys_pressed.test(k)) continue;
        BattleCam::Key key = BattleCam::Key::Other;
        const int32_t s = slot(k);
        if (s == ui::hk::kMovieMode) key = BattleCam::Key::MovieMode;
        else if (s == ui::hk::kCinematicView) key = BattleCam::Key::CinematicView;
        else if (s == ui::hk::kCameraTether) key = BattleCam::Key::Tether;
        else if (k == ui::vk::kEscape) key = BattleCam::Key::Escape;
        else if (k == ui::vk::kControl || k == 0xA2u || k == 0xA3u) key = BattleCam::Key::Control;  // VK_(L/R)CONTROL
        if (cine().cam.key_down(key, g, p)) {
            raw.keys_pressed.set(k, false);
            if (!modifier_key(k)) {  // a held modifier stays down: the next keys keep their Ctrl / Shift / Alt
                camera_.cam_swallowed.set(k);
                raw.keys_down.set(k, false);
            }
        }
        battle_cam_sync();
    }
    for (uint32_t k = 0; k < 256; ++k)
        if (prev.test(k) && !down.test(k)) {
            if (cine().space_focus_latch.swallow_key_up(static_cast<int32_t>(k))) {
                continue;  // swallowed from MovieMode after CameraFocusSelection press on the same key
            }
            if (slot(k) == ui::hk::kMovieMode) {
                (void)cine().cam.movie_key_up(g, p);
                battle_cam_sync();
            }
        }
    if (!cine().cam.active()) return;
    // The mouse belongs to the controller while it runs: buttons and the wheel never reach the HUD or the world.
    const bool button = raw.buttons_pressed != 0 || raw.buttons_released != 0;
    cine().cam.mouse(raw.mouse_x, raw.mouse_y, raw.width, raw.height, button, raw.wheel, p);
    raw.buttons_pressed = raw.buttons_released = raw.buttons_down = 0;
    raw.wheel = 0.0f;
    battle_cam_sync();
}

void App::battle_cam_step() {
    const auto b = sim::live_battle_view(battle());
    if (!b || !bview_.active()) {
        cinematic_reset();
        return;
    }
    if (const uint64_t clash = cine().cam.shot().clash; clash != 0) {  // 0x2cbc40: the framed clash ended
        const std::vector<ClashEntry> list = clash_list(*b);
        if (std::none_of(list.begin(), list.end(), [clash](const ClashEntry& e) { return e.key == clash; }))
            cine().cam.clash_ended(battle_cam_picks());
    }
    if (cine().cam.shot().bombing_run && !b->bombing_run_in_progress(local_player()))  // #563 0x4aaf00: the run ended
        cine().cam.bombing_run_ended(battle_cam_picks());
    if (cine().cam.active() && !drawn_object(static_cast<objects::ObjectId>(cine().cam.shot().target), nullptr)) cine().cam.stop();  // [port] the object is gone
    battle_cam_sync();
    if (!cine().cam.active()) return;
    // #568 0x4aaf00: a timed shot expires, freezes while the Movie Mode key or Tab is held, or chains.
    const int32_t raw = b->frame() >= cine().cam_start ? static_cast<int32_t>(b->frame() - cine().cam_start) : 0;
    const uint32_t serial = cine().cam.serial();
    const int32_t c = cine().cam.tick(raw, controls_.world.key_down(ui::vk::kTab), battle_cam_picks());
    battle_cam_sync();
    cine().cam_clock = cine().cam.serial() != serial ? 0 : c;
}

// #571 0x49d640 (hp != -1) [H]: B = the Attachment_Bone's world translation (Fire_Bone_A's when the type names no
// Attachment_Bone), d = Fire_Bone_A's world X axis, both on the drawn model's current pose. [port] Without a loaded model
// or those bones: B = the sim's hardpoint position (CombatSystem::hardpoint_world) and d = the object's model X axis;
// retail reads (0, 0, 0) for B and no turn (the identity) when the bone lookups fail.
bool App::hardpoint_frame(const render::SnapshotObject& o, int32_t hp, const ObjectFrame& object_frame, ObjectFrame& out) {
    const sim::TacticalBattle* b = battle();
    if (!b || hp < 0) return false;
    const sim::LiveBattleReadView rv(*b);  // #811
    if (static_cast<uint32_t>(hp) >= rv.hardpoint_count(o.id)) return false;
    const tactical::combat::CombatData& cd = rv.combat_data();
    const tactical::combat::UnitDesc& ud = cd.units[rv.combat_desc_index(o.id)];
    std::string_view attach, fire;
    if (static_cast<size_t>(hp) < ud.hardpoints.size() && ud.hardpoints[static_cast<size_t>(hp)] < cd.hardpoints.size()) {
        const objects::TypeIndex ht = data_.types.resolve_name(cd.hardpoints[ud.hardpoints[static_cast<size_t>(hp)]].name);
        if (ht != objects::kNone) {
            attach = ascii_trim(data_.types.get_string(ht, "Attachment_Bone"));
            fire = ascii_trim(data_.types.get_string(ht, "Fire_Bone_A"));
        }
    }
    assets::Mat3x4 ma, mf;
    const bool have_a = bview_.bone_world(o, attach, ma), have_f = bview_.bone_world(o, fire, mf);
    ui::Vec3 at;
    if (have_a) at = {ma.m[0][3], ma.m[1][3], ma.m[2][3]};
    else if (have_f) at = {mf.m[0][3], mf.m[1][3], mf.m[2][3]};
    else if (tactical::Vec3 p; rv.hardpoint_world(o.id, hp, p)) at = p;
    else at = object_frame.position;
    const ui::Vec3 d = have_f ? ui::Vec3{mf.m[0][0], mf.m[1][0], mf.m[2][0]} : object_frame.axis[0];
    out = hardpoint_eye_frame(at, d);
    return true;
}

// 0x49cd00 for the battle cam: the keyed eye / look on the framed object's drawn transform, the eye smoothing, the look
// filter (#671), near / far 1 / 10000 (0x49b1a0). #571 0x49bdf0: the FOV from the shot's FOV keys or zoom trigger, F0 =
// the tactical camera's FOV. [port] #1606: keep a longer XML far plane in space so
// distant hulls stay visible across the sweep (tier 1, TR menu flyby).
bool App::battle_cam_camera(ui::CameraParams& cp) {
    if (!cine().cam.active()) return false;
    const bool demo = demo_session();
    const BattleCamShot& s = cine().cam.shot();
    const int32_t c = cine().cam_clock;
    // Feed the smoothing and look predictor one consistent pose per tick. Sampling
    // the first interpolated draw instead makes their history depend on render rate.
    const auto snapshot = demo ? bview_.latest_snapshot() : nullptr;
    const auto& subjects = snapshot ? snapshot->objects : bview_.frame().objects;
    KeyAnchors an{};
    if (const auto* o = camera_object(subjects, static_cast<objects::ObjectId>(s.target), &an.first)) {
        an.z_first = shot_z_adjust(o->type);
        an.hardpoint = an.first;  // [port] #571 tier 1: an unknown hardpoint falls back to the object
        if (s.hardpoint >= 0) (void)hardpoint_frame(*o, s.hardpoint, an.first, an.hardpoint);
    }
    if (s.second != 0) {
        if (const auto* o = camera_object(subjects, static_cast<objects::ObjectId>(s.second), &an.second))
            an.z_second = shot_z_adjust(o->type);
    }
    if (!cine().cam.resolve_anchors(an, demo)) return false;
    const float alpha = demo ? cine().render_alpha : 1.0f;
    const CinematicPose keys = sample_battle_shot(s, an, c, 1.0f);
    ui::Vec3 keyed = keys.eye;
    // #564 (+0x315 [H]): on land, with the sticky clamp set, the eye keeps over the ground; before the smoothing.
    if (!bview_.space() && cine().cam.terrain_clamp() && bview_.scene()) {
        const terrain::MapData* m = &bview_.scene()->map();
        keyed = terrain_clamped_eye(keyed, [m](float x, float y) { return m->terrain.sample_height(x, y); });
    }
    ui::Vec3 eye = cine().cam.smooth_eye(keyed, static_cast<float>(c), demo);
    // [port] #1466 / #1543: keep space BattleCam / main-menu flyby eye clear of live drawn combat-unit hulls so shots
    // never clip inside Star Destroyer hulls or rear engines, without letting background scenery (skydomes / auroras
    // like Space_Aurora_Brown_02, flags kSnapBackground) or non-combat props eject the camera outside the skybox.
    const auto clear_eye = [&](ui::Vec3 position, std::span<const render::SnapshotObject> units) {
        if (!bview_.space()) return position;
        if (const sim::TacticalBattle* b = battle()) {
            const sim::LiveBattleReadView rv(*b);
            constexpr uint8_t kInactive = render::kSnapDying | render::kSnapFogHidden | render::kSnapCorpse | render::kSnapContained;
            std::vector<HullClearanceObject> hulls;
            hulls.reserve(units.size());
            for (const render::SnapshotObject& obj : units) {
                ui::Vec3 he = bview_.type_half_extents(obj.type);
                if (!(he.x > 0.0f) || !(he.y > 0.0f) || !(he.z > 0.0f)) {
                    const float tr = bview_.type_radius(obj.type);
                    he = tr > 0.0f ? ui::Vec3{tr, tr, tr} : ui::Vec3{};
                }
                hulls.push_back(HullClearanceObject{
                    .position = {obj.position.x, obj.position.y, obj.position.z},
                    .half_extents = {he.x, he.y, he.z},
                    .drawable = (obj.flags & render::kSnapDrawable) != 0,
                    .background = (obj.flags & render::kSnapBackground) != 0,
                    .hidden_or_inactive = (obj.flags & kInactive) != 0,
                    .combat_unit = rv.has_combat_unit(obj.id),
                });
            }
            return clear_space_battle_cam_eye(position, hulls, 16.0f, cine().clearance_z);
        }
        return position;
    };
    const ui::Vec3 unblocked = eye;
    eye = clear_eye(eye, subjects);
    cine().clearance_z = eye.z;
    // #571 0x49bdf0: fit the zoom target. [port] #1606 tier 1: during a flyby the
    // clearance push can move the camera far from its keys. Use the drawn distance
    // to the target so the fit follows the view, even for an off-centre look key.
    const float f0 = bview_.camera().fov_deg();
    std::optional<float> radius;
    ui::Vec3 dl = keys.look - keys.eye;
    if (const uint32_t zt = cine().cam.fov().target(); zt != 0) {
        ObjectFrame target;
        if (const auto* oz = camera_object(subjects, static_cast<objects::ObjectId>(zt), &target)) {
            const ui::Vec3 e = shot_half_extents(oz->type);
            radius = std::sqrt(tactical::dot(e, e));
            if (demo && bview_.space()) dl = target.position - eye;
        }
    }
    const float fov = cine().cam.shot_fov(c, f0, radius, std::sqrt(tactical::dot(dl, dl)), alpha);
    if (fov != f0)
        cp.fov_x = ui::tactical_fov_x(fov, static_cast<float>(targets_.width) / static_cast<float>(std::max(1u, targets_.height)));
    ui::Vec3 look = cine().cam.filter_look(keys.look, c);  // #671 0x4a96d0, after the smoothing
    if (demo) {
        const auto sample = cine().flyby.sample(c, alpha, unblocked, look, eye - unblocked);
        // A curve between two clear endpoints can graze a moving hull.
        eye = clear_eye(sample.eye, bview_.frame().objects);
        look = eye + (sample.look - sample.eye);
    }
    // #572 0x49cd00 [H]: the roll keys (degrees), plus the shake's roll.
    float roll = cine().cam.shot_roll(c);
    if (c > 0 && alpha < 1.0f) roll = cine().cam.shot_roll(c - 1) * (1.0f - alpha) + roll * alpha;
    const CinematicPose pose = apply_shake(eye, look, roll, cine().shake, c, alpha, demo ? &cine().flyby_up : nullptr);
    cp.eye = pose.eye;
    cp.target = pose.look;
    cp.up = pose.up;
    cp.roll = pose.roll_deg * (3.14159265358979f / 180.0f);
    const ui::Vec3 d = pose.eye - pose.look;
    const float dist = std::sqrt(tactical::dot(d, d));
    if (dist > 0.0f) {
        cp.distance = dist;
        cp.orbit_yaw = std::atan2(d.y, d.x);
        cp.orbit_pitch = std::asin(std::clamp(d.z / dist, -1.0f, 1.0f));
    }
    cp.znear = 1.0f;
    cp.zfar = battle_cam_far_clip(bview_.space(), cp.zfar);
    return true;
}

// b_camera_t (0x347100 [H]): pitch and yaw back to the XML defaults when they differ (0x2ce420 / 0x2cf880), otherwise
// the battle cam toggles (0x2cca80(ctrl, 0)).
void App::camera_button() {
    if (!bview_.active()) return;
    ui::TacticalCameraController& cam = bview_.camera();
    if (!cam.pitch_yaw_at_defaults()) {
        cam.reset_pitch_yaw();
        return;
    }
    cine().cam.toggle(battle_cam_gates(), battle_cam_picks());
    battle_cam_sync();
}

// The letterbox bar overlay (0x140a28c10 [M]): two black bars, each Camera_FX_Manager_Letterbox_Height x level of the
// screen height, over the world and under the dialogs. The level is the higher of the TSW shot's bars and the story
// overlay's (the scripts' Letter_Box_* and a story-linked battle's start, story_ui.hpp battle_start_overlay).
float App::letterbox_level() const { return std::max(cine().letterbox.level(), story_.bars()); }

bool App::story_text_on_bars() const { return game::story_text_over_letterbox(letterbox_level(), ui_.gui.has_focus()); }

void App::draw_letterbox(ui::HudDrawList& dl, const ui::HudCanvas& canvas, uint32_t w, uint32_t h) {
    const float level = letterbox_level();
    if (!(level > 0.0f)) return;
    const float fw = static_cast<float>(w), fh = static_cast<float>(h);
    const float bar = std::clamp(camera_.letterbox_height, 0.0f, 0.5f) * level * fh;
    if (!(bar > 0.0f)) return;
    ui::HudQuad top, bottom;
    top.min = canvas.pixel_to_canvas(0.0f, bar);
    top.max = canvas.pixel_to_canvas(fw, 0.0f);
    bottom.min = canvas.pixel_to_canvas(0.0f, fh);
    bottom.max = canvas.pixel_to_canvas(fw, fh - bar);
    top.color = bottom.color = {0, 0, 0, 255};
    dl.add(0, ui::HudList::Alpha, top);
    dl.add(0, ui::HudList::Alpha, bottom);
    // #1105: the speaker's line across the top bar, as retail's Kessel intro (the HUD list, where the story overlay
    // draws, is under the bars).
    if (story_text_on_bars()) build_story_text(dl, canvas);
}

// ---------------------------------------------------------------------------------------------- the attract demo
// Per frame (0x22c50): input (keys, buttons, wheel, mouse motion) refreshes the idle clock and never stops the demo;
// idle past Start_Timeout = the demo's tactical pause (step_sim); the map cycles after its delay once the user idles.
bool App::attract_step(const ui::InputFrame& raw) {
    if (!script_.empty() || bench_active()) return false;  // BM2a: no attract demo
    const bool input = raw.keys_pressed != ui::KeySet{} || raw.buttons_pressed != 0 || raw.wheel != 0.0f;
    using D = AttractController::Dialogs;
    const D dialogs = !driver_.attract.armed() ? D::None : ui_.gui.find("IDD_MAIN_MENU_DIALOG") ? D::MainMenu : ui_.gui.top() ? D::Other : D::None;
    const bool finished = screen() == Screen::Menu && demo_session() && session_->skirmish_over();
    if (driver_.step(now_s_, raw.mouse_x, raw.mouse_y, input, dialogs, finished) == AttractController::Request::None) return false;
    if (start_attract_map()) return true;
    stop_attract();
    return false;
}

// The demo session (0x22f10): a land or space battle with no human - the players of faction indices 0 and 6 (FoC: Rebel /
// BasicRebel and Underworld / AI_Player_Underworld; GameSession picks them) - on the controller's map. EaW .rec entries (Gabriel 2026-10-28): the recording is not replayed;
// its header names the map ([port] scan, attract_rec_map) and the same live demo runs there; no map path -> the entry is
// skipped with a warning. [port] fallback: the first space skirmish map when the configured demo cannot start.
bool App::start_attract_map() {
    SessionChoice c;  // make_session_spec's Attract kind (seed + start count, frames past the cycle, no end hold)
    c.kind = GameKind::Attract;
    c.attract_start = driver_.attract.starts();
    c.attract_cycle_seconds = driver_.attract.cycle_delay();
    // no slot factions - the demo's sides are faction indices (GameSession, 0x22f10); empty slots take the data's
    // default_skirmish_faction for the scaffolding galaxy.
    std::vector<std::string> maps;
    std::string entry = driver_.attract.map();
    if (is_attract_recording(entry)) {
        std::vector<uint8_t> bytes;
        const std::string names[] = {"Recordings\\" + entry, "Data\\Recordings\\" + entry, entry};
        bool read = false;
        for (const std::string& n : names)
            if (!read && data_.files->read(n, bytes)) read = true;
        const std::string m = read ? attract_rec_map(bytes) : std::string();
        if (m.empty()) std::fprintf(stderr, "[warn] attract: %s: %s - entry skipped\n", entry.c_str(), read ? "no map path in the header" : "not found");
        entry = m;
    }
    if (!entry.empty()) maps.push_back(entry);
    const std::vector<std::string> space = skirmish_space_maps(data_);
    if (!space.empty() && (maps.empty() || maps.front() != space.front())) maps.push_back(space.front());
    for (const std::string& m : maps) {
        c.map = m;
        if (start_session(make_session_spec(c, session_options()))) {
            ++driver_.attract_runs;
            driver_.demo.restart();
            audio_flags();
            std::printf("attract: demo on %s (start %" PRIu64 ")\n", m.c_str(), driver_.attract.starts());
            return true;
        }
    }
    return false;
}

// 0x22bf0: the demo game ends; the dialogs, the menu music and screen() are the caller's.
void App::stop_attract() {
    driver_.stop();
    if (demo_session()) end_session();
    audio_flags();
}

// [port] The original films the demo with the in-game cinematic camera ("interesting object" shots, combat shots first;
// shot logic untraced, legacy docs/re/MAIN_MENU_BACKGROUND.md §3.1 step 8; a code-driven camera, no camera data in the map or the demo's
// Lua). Stand-in [M]: 8 s shots, each on the next live combat unit (ascending id, cycling); the camera keeps a side view of
// that hull (attract_mode.hpp demo_shot_yaw_deg: playtest 3 t14, hulls were seen nose-on), pitch 35, the tactical zoom stays.
// Presentation only (wall time).
void App::demo_camera() {
    const sim::TacticalBattle* b = battle();
    if (!b || !bview_.active()) return;
    // [port: Gabriel 2026-12-08] Live play: the battle cam's shot chain (docs/re/BATTLE_CAM.md: Movie Mode's first pick,
    // then the interesting-object shots - chase, orbit, fly-past, static, hardpoint), the cinematic camera retail films
    // the demo with; it restarts whenever the chain runs out. Scripted runs keep the stand-in below (its shot checks).
    if (script_.empty()) {
        if (!cine().cam.active()) {
            cine().cam.toggle(battle_cam_gates(), battle_cam_picks());
            battle_cam_sync();
        }
        if (cine().cam.active()) return;
    }
    const sim::LiveBattleReadView rv(*b);  // #811
    const std::vector<render::SnapshotObject>& objs = bview_.frame().objects;
    const render::SnapshotObject* target = nullptr;
    DemoCamera& demo = driver_.demo;
    const DemoCameraTuning tune;
    for (const render::SnapshotObject& o : objs)
        if (o.id == demo.target && rv.has_combat_unit(o.id)) target = &o;
    if (!target || demo.shot_start < 0.0 || now_s_ - demo.shot_start > tune.shot_seconds) {
        std::vector<const render::SnapshotObject*> units;
        // [M] only hulls that are drawn (model, not fogged / contained / dying) and fly (no stations).
        constexpr uint8_t kNotShown = render::kSnapDying | render::kSnapBackground | render::kSnapFogHidden | render::kSnapCorpse | render::kSnapContained;
        for (const render::SnapshotObject& o : objs) {
            if (o.owner < 0 || !rv.has_combat_unit(o.id) || (o.flags & render::kSnapDrawable) == 0 || (o.flags & kNotShown) != 0) continue;
            if (const auto movement = rv.movement(o.id); movement && movement->max_speed > 0.0f) units.push_back(&o);
        }
        if (units.empty())
            for (const render::SnapshotObject& o : objs)
                if (o.owner >= 0 && rv.has_combat_unit(o.id)) units.push_back(&o);
        if (units.empty()) return;
        // mcx4 (MCX4_T11_T12_RE_ANSWERS §C2): the interesting object by the Saliency_* score. [port] the shown target is
        // left out while another candidate exists (variety between shots); size = the squared target radius, power =
        // the type's AI_Combat_Power, speed = the current speed (per-tick distance).
        SaliencyTargets targets(SaliencyTargets::SelfTargets::Exclude);
        const auto cands = targets.demo_candidates(units, [&](int32_t id) { return rv.current_target(id); }, demo.target);
        std::vector<game::SaliencyFeatures> feats;
        for (const render::SnapshotObject* u : cands) {
            const float r = rv.target_radius(u->id);
            feats.push_back(saliency_features(*u, r * r, targets, rv));
        }
        const size_t pick = game::saliency_pick(feats, driver_.saliency);
        target = pick < cands.size() ? cands[pick] : units[demo.shots % units.size()];
        ++demo.shots;
        demo.target = target->id;
        demo.shot_start = now_s_;
        demo.stats.run = 0;
        if (demo.side_view) demo.yaw = demo_side_yaw_deg(target->facing.x, target->facing.y, bview_.camera().yaw_deg());  // a cut
    }
    ui::TacticalCameraController& cam = bview_.camera();
    cam.jump_to({target->position.x, target->position.y, target->position.z});
    if (demo.side_view) {
        demo.yaw = demo_shot_yaw_deg(demo.yaw, target->facing.x, target->facing.y, static_cast<float>(now_s_ - demo.shot_start), dt_, tune);
        cam.set_yaw_deg(demo.yaw);
        cam.set_pitch_deg(tune.pitch_deg);
    } else {
        cam.rotate(4.0f * dt_, 0.0f);
    }
    cam.step(dt_);
    // Statistics of what the camera now shows (view direction from the pose, so the yaw convention is checked too).
    const ui::CameraParams cp = cam.params(16.0f / 9.0f);
    const float vx = cp.target.x - cp.eye.x, vy = cp.target.y - cp.eye.y, vl = std::sqrt(vx * vx + vy * vy);
    if (vl < 1e-3f) return;
    const float yaw_now = std::atan2(vx, vy) * (180.0f / 3.14159265f);
    ++demo.stats.frames;
    if (demo_view_alignment(yaw_now, target->facing.x, target->facing.y) > 0.866f) {
        ++demo.stats.target_nose_on;
        demo.stats.longest_run = std::max(demo.stats.longest_run, ++demo.stats.run);
    } else {
        demo.stats.run = 0;
    }
    for (const render::SnapshotObject& o : objs) {
        if (o.owner < 0 || !rv.has_combat_unit(o.id)) continue;
        const float dx = o.position.x - cp.target.x, dy = o.position.y - cp.target.y;
        if (dx * dx + dy * dy > cam.distance() * cam.distance()) continue;  // roughly what is on screen
        ++demo.stats.hulls;
        if (demo_view_alignment(yaw_now, o.facing.x, o.facing.y) > 0.866f) ++demo.stats.hulls_nose_on;
    }
}

}  // namespace alamo_game_app
