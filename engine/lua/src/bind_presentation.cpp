// Binding family: camera, cinematics, fades, fog, audio and UI (L1 stage 2).
//
// Every binding here records a PresentationEvent (sim frame + arguments) into the VM's
// PresentationLog and updates PresentationState (alamo/lua/presentation.hpp). Attached galactic
// particles also affect the owner's free-store count.
// Argument contracts and messages: legacy docs/re/LUA_API.md "Binding map" (the original's own strings).
// Behaviour the docs do not give is marked [inferred].
// Exception: Promote_To_Space_Cinematic_Layer moves the object (ScriptMovementHooks::teleport); likewise (mcx6)
// Do_End_Cinematic_Cleanup suspends and moves the objects it cleans up (ObjectBridge state + the teleport hook).
// Exception: Resume_Hyperspace_In also clears the host's reinforcement hold through
// ScriptMovementHooks::resume_hyperspace_in (script_gaps.hpp) when a tactical host installed it; likewise
// Set_New_Environment changes the mode's environment through ScriptEnvironmentHooks::set_new_environment.
#include <map>
#include <string>
#include <vector>

#include "alamo/lua/object_bridge.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/script_gaps.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#if ALAMO_LUA_PLAYERS
#include "alamo/galactic/campaign.hpp"
#include "alamo/lua/players.hpp"
#endif
#include "vm_internal.hpp"

namespace alamo::lua {

using detail::Call;
using Arg = PresentationArg;

namespace {

PresentationLog& log_of(Call& c) { return detail::presentation_of(*c.vm); }
uint32_t frame_of(const Call& c) { return c.vm->frame; }

using detail::is_bool;  // vm_internal.hpp
bool boolean(const Call& c, int i) { return lua_toboolean(c.L, c.idx(i)) != 0; }

const detail::Ud* engine_ud(const Call& c, int i) {
    if (!c.has(i) || lua_type(c.L, c.idx(i)) != LUA_TUSERDATA) return nullptr;
    return static_cast<const detail::Ud*>(lua_touserdata(c.L, c.idx(i)));
}

// "Position of some sort": a game object (markers, units), a PositionWrapper or an AI target.
// [inferred] dead objects are accepted (their last id is recorded).
bool is_position(const Call& c, int i) {
    const detail::Ud* ud = engine_ud(c, i);
    return ud && (ud->cls == detail::cls_game_object() || ud->cls == detail::cls_position() || ud->cls == detail::cls_target());
}

bool is_object(const Call& c, int i) {
    const detail::Ud* ud = engine_ud(c, i);
    return ud && ud->cls == detail::cls_game_object();
}

Arg to_arg(const Call& c, int i) {
    Arg a;
    if (!c.has(i)) return a;
    switch (lua_type(c.L, c.idx(i))) {
        case LUA_TNIL: break;
        case LUA_TBOOLEAN:
            a.kind = Arg::Kind::Bool;
            a.b = boolean(c, i);
            break;
        case LUA_TNUMBER:
            a.kind = Arg::Kind::Number;
            a.number = c.number(i);
            break;
        case LUA_TSTRING:
            a.kind = Arg::Kind::String;
            a.text = std::string(c.string(i));
            break;
        case LUA_TUSERDATA: {
            const detail::Ud* ud = engine_ud(c, i);
            if (ud->cls == detail::cls_game_object()) {
                a.kind = Arg::Kind::Object;
                a.id = ud->id;
            } else if (ud->cls == detail::cls_player()) {
                a.kind = Arg::Kind::Player;
                a.id = ud->id;
            } else if (ud->cls == detail::cls_type()) {
                a.kind = Arg::Kind::Type;
                a.id = static_cast<int32_t>(ud->value);
            } else {
                a.kind = Arg::Kind::Other;
                a.text = ud->cls < detail::class_names().size() ? detail::class_names()[ud->cls] : "userdata";
                a.id = ud->id;
            }
            break;
        }
        default:
            a.kind = Arg::Kind::Other;
            a.text = lua_typename(c.L, lua_type(c.L, c.idx(i)));
            break;
    }
    return a;
}

Arg self_arg(const Call& c) {
    Arg a;
    a.kind = Arg::Kind::Object;
    a.id = c.self->id;
    return a;
}

// Records the call with all its arguments (receiver first for GameObjectWrapper methods).
PresentationEvent& record(Call& c, PresentationOp op, bool with_self = false) {
    PresentationEvent& e = log_of(c).record(frame_of(c), op);
    if (with_self) e.args.push_back(self_arg(c));
    for (int i = 1; i <= c.nargs; ++i) e.args.push_back(to_arg(c, i));
    return e;
}

PresentationState& state(Call& c) { return log_of(c).mutable_state(); }

// ui2 t03 (legacy docs/re/STORY_PRESENTATION_LUA.md 2.4): the position argument is resolved when the script calls, so the host that draws
// the camera needs its coordinates: after the call's own arguments the event carries a String "@pos" and the three Number
// coordinates (an object's position, the PositionWrapper's, or an AI target's: #51 t02, its object's position or the AI
// host's target position, detail::ai_target_arg). Nothing is appended for a dead object, an invalid AI target or a unit
// target whose unit has died (detail::position_arg would fall back to the host position there). The camera calls, the
// cinematic camera keys and Play_Lightning_Effect's two ends all resolve through here.
void append_position(Call& c, PresentationEvent& e, int i) {
    const detail::Ud* ud = engine_ud(c, i);
    if (!ud) return;
    Vec3 p;
    if (ud->cls == detail::cls_game_object()) {
        if (!c.vm->host.store || !detail::object_alive(*c.vm, *ud)) return;
        p = c.vm->host.store->position(detail::object_handle(*ud));
    } else if (ud->cls == detail::cls_position()) {
        p = detail::position_of(*ud);
    } else if (ud->cls == detail::cls_target()) {
        const detail::AiTargetArg a = detail::ai_target_arg(c, i);
        if (a.dead || !a.has_position) return;
        p = a.position;
    } else {
        return;
    }
    Arg tag;
    tag.kind = Arg::Kind::String;
    tag.text = "@pos";
    e.args.push_back(tag);
    for (const float v : {p.x, p.y, p.z}) {
        Arg n;
        n.kind = Arg::Kind::Number;
        n.number = static_cast<double>(v);
        e.args.push_back(n);
    }
}

// ---------------------------------------------------------------- block statuses
//
// The original returns a BinkMovieBlockStatus / LightningEffectBlockStatus userdata; PGBase's
// BlockOnCommand only calls block.IsFinished() and block.Result() on it. Here the status is a Lua
// table with those two functions (self-contained in this family: the shared BlockingStatus userdata
// class is not owned here). IsFinished compares the VM's sim frame with the block's end frame.
// Result: nil (both originals share the trivial 0x17d070 Result). [inferred] the table form.

int block_is_finished(lua_State* L) {
    auto* vm = static_cast<LuaVm::Impl*>(lua_touserdata(L, lua_upvalueindex(1)));
    const auto id = static_cast<uint32_t>(lua_tonumber(L, lua_upvalueindex(2)));
    lua_pushboolean(L, detail::presentation_of(*vm).block_finished(id, vm->frame) ? 1 : 0);
    return 1;
}

int block_result(lua_State* L) {
    lua_pushnil(L);
    return 1;
}

int push_block(Call& c, uint32_t id) {
    lua_newtable(c.L);
    lua_pushstring(c.L, "IsFinished");
    lua_pushlightuserdata(c.L, c.vm);
    lua_pushnumber(c.L, static_cast<lua_Number>(id));
    lua_pushcclosure(c.L, block_is_finished, 2);
    lua_rawset(c.L, -3);
    lua_pushstring(c.L, "Result");
    lua_pushcfunction(c.L, block_result);
    lua_rawset(c.L, -3);
    return 1;
}

// ---------------------------------------------------------------- argument checks

// One required float: "<Cls> -- Expected float parameter 1" / "<Cls> -- Invalid parameter 1, expected a float".
bool need_float1(Call& c, const char* cls) {
    if (!c.has(1)) {
        c.script_error_stop("%s -- Expected float parameter 1", cls);
        return false;
    }
    if (!c.is_number(1)) {
        c.script_error_stop("%s -- Invalid parameter 1, expected a float", cls);
        return false;
    }
    return true;
}

bool need_float2(Call& c, const char* cls) {
    if (c.nargs < 2) {
        c.script_error_stop("%s -- Expected float parameter 1, float parameter 2", cls);
        return false;
    }
    for (int i = 1; i <= 2; ++i)
        if (!c.is_number(i)) {
            c.script_error_stop("%s -- Invalid parameter %d, expected a float", cls, i);
            return false;
        }
    return true;
}

// One required bool, the Lua* family form.
bool need_bool1(Call& c, const char* cls) {
    if (!c.has(1)) {
        c.script_error_stop("%s -- Expected bool parameter 1", cls);
        return false;
    }
    if (!is_bool(c, 1)) {
        c.script_error_stop("%s -- invalid type for parameter 1. Expected bool.", cls);
        return false;
    }
    return true;
}

// The *Class family form: exact count, then per-parameter types.
bool need_count(Call& c, const char* name, int n) {
    if (c.nargs != n) {
        c.script_error_stop("%s -- invalid number of parameters. Expected %d, got %d.", name, n, c.nargs);
        return false;
    }
    return true;
}

bool need_string(Call& c, const char* name, int i, const char* what = "string") {
    if (!c.is_string(i)) {
        c.script_error_stop("%s -- invalid type for parameter %d. Expected %s.", name, i, what);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- camera / cinematics

int g_start_cinematic_camera(Call& c) {
    if (c.has(1) && !lua_isnil(c.L, c.idx(1)) && !is_bool(c, 1))
        return c.script_error_stop("LuaStartCinematicCamera -- invalid type for parameter 1. Expected bool.");
    record(c, PresentationOp::StartCinematicCamera);
    PresentationState& s = state(c);
    s.camera = CameraMode::Cinematic;
    s.cinematic_letterbox_arg = is_bool(c, 1) ? boolean(c, 1) : true;
    s.tactical_blend.set(0.0, frame_of(c));
    return 0;
}

int g_end_cinematic_camera(Call& c) {
    record(c, PresentationOp::EndCinematicCamera);
    PresentationState& s = state(c);
    s.camera = CameraMode::Tactical;
    s.camera_key = {};
    s.target_key = {};
    s.tactical_blend.set(0.0, frame_of(c));
    return 0;
}

int g_start_cinematic_mode(Call& c) {
    record(c, PresentationOp::StartCinematicMode);
    state(c).cinematic_mode = true;
    return 0;
}

int g_end_cinematic_mode(Call& c) {
    record(c, PresentationOp::EndCinematicMode);
    state(c).cinematic_mode = false;
    return 0;
}

// Set_Cinematic_*_Key(position, x|dist, y|pitch, z|yaw, euler, attach_object|0, use_object_rotation,
// animation): a cut. Transition_Cinematic_*_Key: same with the time (seconds) as parameter 2.
// q6 t11 (legacy docs/re/LUA_API.md): an invalid position is a warning and the binding returns (the complete warning list).
// #1665: all four take that many arguments or more (retail tests count < 8 / count < 9: 0x543be0, 0x5442e0, 0x544fc0,
// 0x545630; FoC Underworld Act I M03 passes 9 to Set_Cinematic_Target_Key); the message says "Expected 8".
// binding-args: Set_Cinematic_Camera_Key 8 any
// binding-args: Set_Cinematic_Target_Key 8 any
// binding-args: Transition_Cinematic_Camera_Key 9 any
// binding-args: Transition_Cinematic_Target_Key 9 any
int set_key(Call& c, const char* cls, PresentationOp op, bool camera, bool transition) {
    const int expected = transition ? 9 : 8;
    if (c.nargs < expected) return c.script_error_stop("%s -- Expected %d parameters", cls, expected);
    if (!is_position(c, 1)) return c.script_warning(Call::Warning::InvalidArgument, "%s -- Invalid parameter 1, expected a position.", cls);
    if (!c.is_number(2)) return c.script_error_stop("%s -- Invalid parameter 2, expected a float", cls);
    append_position(c, record(c, op), 1);
    PresentationState& s = state(c);
    CameraKey& k = camera ? s.camera_key : s.target_key;
    k.set = true;
    k.args.clear();
    for (int i = 1; i <= c.nargs; ++i)
        if (!(transition && i == 2)) k.args.push_back(to_arg(c, i));
    k.start = frame_of(c);
    k.end = k.start + (transition ? seconds_to_frames(c.number(2)) : 0u);
    return 0;
}

int g_set_camera_key(Call& c) {
    return set_key(c, "LuaSetCinematicCameraKey", PresentationOp::SetCinematicCameraKey, true, false);
}
int g_set_target_key(Call& c) {
    return set_key(c, "LuaSetCinematicTargetKey", PresentationOp::SetCinematicTargetKey, false, false);
}
int g_transition_camera_key(Call& c) {
    return set_key(c, "LuaTransitionCinematicCameraKey", PresentationOp::TransitionCinematicCameraKey, true, true);
}
int g_transition_target_key(Call& c) {
    return set_key(c, "LuaTransitionCinematicTargetKey", PresentationOp::TransitionCinematicTargetKey, false, true);
}

// [inferred] blends the cinematic camera back to the tactical one over the time; the camera stays
// in cinematic mode until End_Cinematic_Camera (shipped scripts: Transition_To_Tactical_Camera(t)
// Sleep(t) ... End_Cinematic_Camera()).
int g_transition_to_tactical(Call& c) {
    if (!need_float1(c, "LuaTransitionToTacticalCamera")) return 0;
    record(c, PresentationOp::TransitionToTacticalCamera);
    Ramp& r = state(c).tactical_blend;
    r.set(0.0, frame_of(c));
    r.go(1.0, frame_of(c), seconds_to_frames(c.number(1)));
    return 0;
}

int focus(Call& c, const char* msg, PresentationOp op) {
    if (!is_position(c, 1)) return c.script_warning(Call::Warning::InvalidArgument, "%s", msg);
    append_position(c, record(c, op), 1);
    PresentationState& s = state(c);
    s.camera_focus = to_arg(c, 1);
    s.following = false;
    return 0;
}

int g_point_camera_at(Call& c) {
    return focus(c, "LuaPointCamera -- Expected position parameter 1", PresentationOp::PointCameraAt);
}
int g_scroll_camera_to(Call& c) {
    return focus(c, "LuaScrollCameraTo -- Expected position parameter 1", PresentationOp::ScrollCameraTo);
}

// No contract strings: [inferred] Camera_To_Follow(object) follows it, no / nil argument stops.
int g_camera_to_follow(Call& c) {
    record(c, PresentationOp::CameraToFollow);
    PresentationState& s = state(c);
    s.following = is_object(c, 1);
    if (s.following) s.camera_focus = to_arg(c, 1);
    return 0;
}

int g_rotate_camera_by(Call& c) {
    if (!need_float2(c, "LuaRotateCameraBy")) return 0;
    record(c, PresentationOp::RotateCameraBy);
    return 0;
}
int g_rotate_camera_to(Call& c) {
    if (!need_float2(c, "LuaRotateCameraTo")) return 0;
    record(c, PresentationOp::RotateCameraTo);
    return 0;
}
int g_zoom_camera(Call& c) {
    if (!need_float2(c, "LuaZoomCamera")) return 0;
    record(c, PresentationOp::ZoomCamera);
    return 0;
}

int g_cinematic_zoom(Call& c) {
    if (c.nargs < 2) return c.script_error_stop("LuaCinematicZoom -- Expected float param 1 time, float param 2 delta");
    if (!c.is_number(1)) return c.script_error_stop("LuaCinematicZoom -- Invalid parameter 1, expected a float");
    if (!c.is_number(2)) return c.script_error_stop("LuaCinematicZoom -- Invalid parameter 2, expected a float");
    record(c, PresentationOp::CinematicZoom);
    return 0;
}

int g_set_cinematic_environment(Call& c) {
    if (!need_bool1(c, "LuaSetCinematicEnvironment")) return 0;
    record(c, PresentationOp::SetCinematicEnvironment);
    state(c).cinematic_environment = boolean(c, 1);
    if (ObjectBridge* b = c.vm->owner ? attached_object_bridge(*c.vm->owner) : nullptr; b && b->script_hooks && b->script_hooks->set_cinematic_environment)
        b->script_hooks->set_cinematic_environment(boolean(c, 1));  // the sim-side environment switch
    return 0;
}

// Set_New_Environment(int) (0x5448a0; legacy docs/re/LUA_API.md contract strings; no shipped call sites): recorded, then
// the tactical host's ScriptEnvironmentHooks::set_new_environment with the int argument (the mode clamps it,
// CU8F_T03_T05_RE §2.2). [port] the number is truncated toward zero like every int argument (detail::to_int).
int g_set_new_environment(Call& c) {
    if (!c.has(1)) return c.script_error_stop("LuaSetNewEnvironment -- Expected int parameter 1");
    if (!c.is_number(1)) return c.script_error_stop("LuaSetNewEnvironment -- invalid type for parameter 1. Expected int.");
    record(c, PresentationOp::SetNewEnvironment);
    if (ObjectBridge* b = c.vm->owner ? attached_object_bridge(*c.vm->owner) : nullptr; b && b->script_hooks && b->script_hooks->set_new_environment)
        b->script_hooks->set_new_environment(detail::to_int(c.number(1)));
    return 0;
}

// mcx6 t05 (legacy docs/re/MCX6_T05_CINEMATIC_BINDINGS.md §3, 0x5433f0): the object moves to its own position raised by 20000 on z
// (the cinematic layer above the battlefield) through the reposition 0x3abb80, which Teleport uses too: the tactical host's
// ScriptMovementHooks::teleport (store, movement, combat, trees), the facing kept; without one the store position. Its
// cinematic camera keys and the scripts' Get_Position then see the raised object. Outside a tactical mode retail's
// "Command only valid in a tactical game." is a script error: the dispatcher's mode gate (bindings.cpp kTacticalGlobals /
// kGateTexts, before the argument checks). [port] Its "... only valid in a land or space tactical game." for another
// tactical kind has no port case (every port tactical store is land or space).
// binding-effect: Promote_To_Space_Cinematic_Layer full z + 20000 through ScriptMovementHooks::teleport (legacy docs/re/MCX6_T05_CINEMATIC_BINDINGS.md §3)
int g_promote_to_space_cinematic_layer(Call& c) {
    if (!c.has(1)) return c.script_error_stop("LuaPromoteToSpaceCinematicLayer -- Expected gameobject parameter 1");
    if (!is_object(c, 1)) return c.script_error_stop("LuaPromoteToSpaceCinematicLayer -- Invalid parameter 1, expected a game object");
    record(c, PresentationOp::PromoteToSpaceCinematicLayer);
    const detail::Ud* ud = engine_ud(c, 1);
    objects::ObjectStore* st = c.vm->host.store;
    if (!st || !detail::object_alive(*c.vm, *ud)) return 0;
    const objects::ObjectHandle h = detail::object_handle(*ud);
    Vec3 p = st->position(h);
    p.z += 20000.0f;
    if (ObjectBridge* b = c.vm->owner ? attached_object_bridge(*c.vm->owner) : nullptr; b && b->script_hooks && b->script_hooks->teleport)
        b->script_hooks->teleport(h, p, st->facing(h));
    else
        st->set_position(h, p);
    return 0;
}

// Do_End_Cinematic_Cleanup() (0x541e20 -> 0x38ed10 per object; MCX6_T05_CINEMATIC_BINDINGS §2): recorded, and the game
// host hides the objects it cleans up (GameSession::script_cinematics). The sim part (mcx6): only in a tactical mode (a
// bridge with ScriptHooks), every live object of the VM's store with a LOCOMOTOR behaviour, not owned by the
// neutral player and not marked by In_End_Cinematic(true), in store order, has its behaviours suspended and is moved to
// (1, 1, 0) through ScriptMovementHooks::teleport (store, movement, trees; the facing kept; without the hook the store
// position). The suspension is ScriptObjectState::end_cinematic_suspended, which the battle host reads every tick; nothing
// lifts it, as in retail. [port] It stands for retail's per-behaviour suspend virtual (+0xc0) as the port's per-tick unit
// controls: the locomotor does not run and the weapons do not fire (Suspend_Locomotor + Prevent_All_Fire's effects).
// binding-effect: Do_End_Cinematic_Cleanup full locomotor objects suspended (no locomotor run, no fire) and moved to (1, 1, 0) through ScriptMovementHooks::teleport; alamo_game hides them (legacy docs/re/MCX6_T05_CINEMATIC_BINDINGS.md §2)
int g_do_end_cinematic_cleanup(Call& c) {
    record(c, PresentationOp::DoEndCinematicCleanup);
    ObjectBridge* b = c.vm->owner ? attached_object_bridge(*c.vm->owner) : nullptr;
    objects::ObjectStore* st = c.vm->host.store;
    if (!b || !b->script_hooks || !st) return 0;
    const int32_t neutral = detail::neutral_player_id(c);
    const std::map<int32_t, bool>& marks = state(c).in_end_cinematic;
    std::vector<objects::ObjectHandle> gone;
    for (const objects::ObjectHandle h : st->all_objects()) {
        if (!st->alive(h) || !st->has_behavior(h, objects::beh::Locomotor) || st->owner(h) == neutral) continue;
        const auto it = marks.find(st->id(h));
        if (it != marks.end() && it->second) continue;  // obj +0x3c9 set: 0x38ed10 leaves it alone
        gone.push_back(h);
    }
    for (const objects::ObjectHandle h : gone) {
        b->state(st->id(h)).end_cinematic_suspended = true;
        const Vec3 corner{1.0f, 1.0f, 0.0f};
        if (b->script_hooks->teleport)
            b->script_hooks->teleport(h, corner, st->facing(h));
        else
            st->set_position(h, corner);
    }
    return 0;
}

// ---------------------------------------------------------------- screen

// Fades / letterbox ramp from the current level at the call frame. [inferred] linear.
int ramp_to(Call& c, const char* cls, PresentationOp op, Ramp PresentationState::*ramp, double target) {
    if (!need_float1(c, cls)) return 0;
    record(c, op);
    (state(c).*ramp).go(target, frame_of(c), seconds_to_frames(c.number(1)));
    return 0;
}

int g_fade_screen_in(Call& c) {
    return ramp_to(c, "LuaFadeScreenIn", PresentationOp::FadeScreenIn, &PresentationState::fade, 0.0);
}
int g_fade_screen_out(Call& c) {
    return ramp_to(c, "LuaFadeScreenOut", PresentationOp::FadeScreenOut, &PresentationState::fade, 1.0);
}
int g_letter_box_in(Call& c) {
    return ramp_to(c, "LuaLetterBoxIn", PresentationOp::LetterBoxIn, &PresentationState::letterbox, 1.0);
}
int g_letter_box_out(Call& c) {
    return ramp_to(c, "LuaLetterBoxOut", PresentationOp::LetterBoxOut, &PresentationState::letterbox, 0.0);
}

// [inferred] the On/Off forms are instant (no parameters in the original).
int g_fade_on(Call& c) {
    record(c, PresentationOp::FadeOn);
    state(c).fade.set(1.0, frame_of(c));
    return 0;
}
int g_fade_off(Call& c) {
    record(c, PresentationOp::FadeOff);
    state(c).fade.set(0.0, frame_of(c));
    return 0;
}
int g_letter_box_on(Call& c) {
    record(c, PresentationOp::LetterBoxOn);
    state(c).letterbox.set(1.0, frame_of(c));
    return 0;
}
int g_letter_box_off(Call& c) {
    record(c, PresentationOp::LetterBoxOff);
    state(c).letterbox.set(0.0, frame_of(c));
    return 0;
}

// Lock_Controls(1) / Lock_Controls(0). [inferred] any non-zero value locks.
int g_lock_controls(Call& c) {
    if (!need_float1(c, "LuaLockControls")) return 0;
    record(c, PresentationOp::LockControls);
    state(c).controls_locked = c.number(1) != 0.0;
    return 0;
}

int g_cancel_fast_forward(Call& c) {
    record(c, PresentationOp::CancelFastForward);
    state(c).fast_forward = false;
    return 0;
}

int g_enable_fog(Call& c) {
    if (!need_bool1(c, "LuaEnableFog")) return 0;
    record(c, PresentationOp::EnableFog);
    state(c).fog_enabled = boolean(c, 1);
    return 0;
}

int g_enable_distance_fog(Call& c) {
    if (!need_count(c, "Enable_Distance_Fog", 1)) return 0;
    if (!is_bool(c, 1)) return c.script_error_stop("Enable_Distance_Fog -- invalid type for parameter 1. Expected boolean.");
    record(c, PresentationOp::EnableDistanceFog);
    state(c).distance_fog_enabled = boolean(c, 1);
    return 0;
}

// ---------------------------------------------------------------- audio

int g_allow_localized_sfx(Call& c) {
    if (!need_bool1(c, "LuaAllowLocalizedSFX")) return 0;
    record(c, PresentationOp::AllowLocalizedSfx);
    state(c).localized_sfx = boolean(c, 1);
    return 0;
}

int g_weather_audio_pause(Call& c) {
    if (!need_bool1(c, "LuaWeatherAudioPause")) return 0;
    record(c, PresentationOp::WeatherAudioPause);
    state(c).weather_audio_paused = boolean(c, 1);
    return 0;
}

// [inferred] Play_Music overrides the mode-based music until Resume_Mode_Based_Music.
int g_play_music(Call& c) {
    if (!need_count(c, "Play_Music", 1) || !need_string(c, "Play_Music", 1)) return 0;
    record(c, PresentationOp::PlayMusic);
    PresentationState& s = state(c);
    s.music = std::string(c.string(1));
    s.mode_based_music = false;
    return 0;
}

int g_stop_all_music(Call& c) {
    record(c, PresentationOp::StopAllMusic);
    state(c).music.clear();
    return 0;
}

int g_resume_mode_based_music(Call& c) {
    record(c, PresentationOp::ResumeModeBasedMusic);
    PresentationState& s = state(c);
    s.music.clear();
    s.mode_based_music = true;
    return 0;
}

int g_stop_all_speech(Call& c) {
    record(c, PresentationOp::StopAllSpeech);
    return 0;
}

int g_master_volume_restore(Call& c) {
    record(c, PresentationOp::MasterVolumeRestore);
    return 0;
}

// SFXManager.Allow_*(bool): no contract strings in the docs. [inferred] message form.
int sfx_flag(Call& c, const char* name, PresentationOp op, bool PresentationState::*flag) {
    if (!is_bool(c, 1)) return c.script_error_stop("LuaSFXCommandsClassClass::%s -- Expected bool parameter 1", name);
    record(c, op);
    state(c).*flag = boolean(c, 1);
    return 0;
}
int m_allow_ambient_vo(Call& c) {
    return sfx_flag(c, "Allow_Ambient_VO", PresentationOp::SfxAllowAmbientVo, &PresentationState::ambient_vo);
}
int m_allow_enemy_sighted_vo(Call& c) {
    return sfx_flag(c, "Allow_Enemy_Sighted_VO", PresentationOp::SfxAllowEnemySightedVo,
                    &PresentationState::enemy_sighted_vo);
}
int m_allow_hud_vo(Call& c) {
    return sfx_flag(c, "Allow_HUD_VO", PresentationOp::SfxAllowHudVo, &PresentationState::hud_vo);
}
int m_allow_localized_sfx_events(Call& c) {
    return sfx_flag(c, "Allow_Localized_SFXEvents", PresentationOp::SfxAllowLocalizedSfxEvents,
                    &PresentationState::localized_sfx_events);
}
int m_allow_unit_response_vo(Call& c) {
    return sfx_flag(c, "Allow_Unit_Reponse_VO", PresentationOp::SfxAllowUnitResponseVo,
                    &PresentationState::unit_response_vo);
}

int object_sfx(Call& c, const char* method, PresentationOp op) {
    if (c.nargs < 1 || c.nargs > 2)
        return c.script_error_stop("GameObjectWrapper::%s -- invalid number of parameters. Expected 1 or 2, got %d.", method, c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::%s -- invalid type for parameter 1. Expected string.", method);
    if (c.nargs == 2 && !c.is_number(2))
        return c.script_error_stop("GameObjectWrapper::%s -- invalid type for parameter 2. Expected number.", method);
    record(c, op, true);
    return 0;
}
int m_play_sfx_event(Call& c) { return object_sfx(c, "Play_SFX_Event", PresentationOp::ObjectPlaySfxEvent); }
int m_stop_sfx_event(Call& c) { return object_sfx(c, "Stop_SFX_Event", PresentationOp::ObjectStopSfxEvent); }

// ---------------------------------------------------------------- object effects (L1 stage 3)
//
// Recorded for R1 (visibility of sub-objects / emitters) and R4 (particles).
// [inferred] Hide_Sub_Object's float: non-zero hides.

int g_hide_sub_object(Call& c) {
    if (c.nargs != 3)
        return c.script_error_stop("LuaHideSubObject -- Expected gameobject pointer parameter 1, float parameter 2, string parameter 3");
    if (!is_object(c, 1)) return c.script_error_stop("LuaHideSubObject -- Invalid parameter 1, expected a game object");
    if (!c.is_number(2)) return c.script_error_stop("LuaHideSubObject -- Invalid parameter 2, expected a float");
    if (!c.is_string(3)) return c.script_error_stop("LuaHideSubObject -- invalid type for parameter 3. Expected string.");
    record(c, PresentationOp::HideSubObject);
    const int32_t id = engine_ud(c, 1)->id;
    const std::string mesh = ascii_upper(c.string(3));
    const bool hide = c.number(2) != 0.0;
    state(c).hidden_sub_objects[std::to_string(id) + "|" + mesh] = hide;
    // the bridge's hidden-mesh map, which the renderer reads (CampaignBattles::hidden_sub_objects). Not a
    // per-object script state: presentation only, so the bridge's state hash does not change.
    if (ObjectBridge* b = c.vm->owner ? attached_object_bridge(*c.vm->owner) : nullptr) b->set_sub_object_hidden(id, mesh, hide);
    return 0;
}

int m_attach_particle_effect(Call& c) {
    if (c.nargs < 1 || c.nargs > 2)
        return c.script_error_stop("GameObjectWrapper::Attach_Particle_Effect -- Invalid number of parameters. Expected 1 or 2, got %d.",
                      c.nargs);
    const detail::Ud* t = engine_ud(c, 1);
    if (!c.is_string(1) && !(t && t->cls == detail::cls_type()))
        return c.script_error_stop("GameObjectWrapper::Attach_Particle_Effect -- Invalid type for parameter 1. Expected type or type name.");
    if (c.nargs == 2 && !c.is_string(2))
        return c.script_error_stop("GameObjectWrapper::Attach_Particle_Effect -- Invalid type for parameter 2. Expected string.");
    const PresentationEvent& e = record(c, PresentationOp::ObjectAttachParticleEffect, true);
    // OI lua: the resolved request for the render host (presentation.hpp ParticleEffectRequest).
    ParticleEffectRequest r;
    r.frame = e.frame;
    r.seq = e.seq;
    r.object = c.self->id;
    const objects::GameObjectTypes* types = c.vm->host.types;
    if (t && t->cls == detail::cls_type()) {
        if (types && t->value < types->raw().type_count()) {
            r.type = static_cast<int32_t>(t->value);
            r.type_name = std::string(types->name(static_cast<objects::TypeIndex>(t->value)));
        }
    } else {
        r.type_name = std::string(c.string(1));
        if (types) {
            const objects::TypeIndex ti = types->raw().find(r.type_name);
            if (ti != objects::kNone) {
                r.type = static_cast<int32_t>(ti);
                r.type_name = std::string(types->name(ti));
            }
        }
    }
    if (c.nargs == 2) r.bone = std::string(c.string(2));
    // storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §2 [H]): the effect is an object of the type in the parent's store (whatever
    // its Is_Decoration says), owned by the parent's owner, at the parent's position and facing, attached to the parent (it
    // dies with it; a PARTICLE type's Particle_Lifetime_Frames ends it on time); the call returns it. [port] It draws at its
    // own position (the bone only placed the render attachment): the render request is kept only when no object was made.
    // [port] The render request still draws a PARTICLE. The galaxy tracks its lifetime independently of rendering.
    objects::ObjectStore* st = c.vm->host.store;
    const objects::ObjectHandle parent = detail::object_handle(*c.self);
    objects::ObjectHandle made{};
    if (st && st->alive(parent) && r.type >= 0 && types) {
        const auto type = static_cast<objects::TypeIndex>(r.type);
        if (!types->has_behavior(type, objects::BehaviorSet::Union, objects::beh::Particle)) {
            made = detail::spawn_attached_effect(c, parent, type, st->owner(parent), 0.0f, false);
        }
#if ALAMO_LUA_PLAYERS
        else if (LuaPlayerWorld* world = c.vm->owner ? player_world(*c.vm->owner) : nullptr) {
            if (auto* sim = world->galactic(); sim && &sim->store() == st) {
                sim->attach_particle(parent, types->get(type, objects::tags::Particle_Lifetime_Frames));
                r.frame = static_cast<uint32_t>(sim->frame());
            }
        }
#endif
    }
    if (!made) {
        log_of(c).record_particle_effect(std::move(r));
        return 0;
    }
    detail::push_object(c.L, *c.vm, made);
    return 1;
}

int m_cinematic_hyperspace_in(Call& c) {
    if (c.nargs < 1)
        return c.script_error_stop("GameObjectWrapper::Cinematic_Hyperspace_In -- invalid number of parameters. Expected interger value for "
                      "delay frames");
    if (!c.is_number(1)) return c.script_error_stop("GameObjectWrapper::Cinematic_Hyperspace_In -- invalid type for parameter 1. Expected number.");
    ObjectBridge* b = c.vm->owner ? attached_object_bridge(*c.vm->owner) : nullptr;
    // #1778: a simulated flight owns the visibility and sound. Keep the presentation fallback for other hosts.
    if (b && b->script_hooks && b->script_hooks->cinematic_hyperspace_in) {
        if (!b->script_hooks->cinematic_hyperspace_in(detail::object_handle(*c.self), detail::to_int(c.number(1) + 0.5)))
            return 0;
    } else {
        record(c, PresentationOp::ObjectCinematicHyperspaceIn, true);
    }
    if (b && b->find_state(c.self->id)) b->state(c.self->id).hidden = false;
    return 0;
}

int m_in_end_cinematic(Call& c) {
    if (!is_bool(c, 1)) return c.script_error_stop("GameObjectWrapper::Lua_Is_In_End_Cinematic -- Missing required boolean parameter.");
    record(c, PresentationOp::ObjectInEndCinematic, true);
    state(c).in_end_cinematic[c.self->id] = boolean(c, 1);
    return 0;
}

int g_resume_hyperspace_in(Call& c) {
    record(c, PresentationOp::ResumeHyperspaceIn);
    if (ObjectBridge* b = c.vm->owner ? attached_object_bridge(*c.vm->owner) : nullptr; b && b->script_hooks && b->script_hooks->resume_hyperspace_in)
        b->script_hooks->resume_hyperspace_in();  // story t12
    return 0;
}

int m_show_emitter(Call& c) {
    if (c.nargs != 2)
        return c.script_error_stop("GameObjectWrapper::Show_Emitter -- invalid number of parameters. Expected 2, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Show_Emitter -- invalid type for parameter 1. Expected string.");
    if (!is_bool(c, 2)) return c.script_error_stop("GameObjectWrapper::Show_Emitter -- invalid type for parameter 2. Expected boolean.");
    record(c, PresentationOp::ObjectShowEmitter, true);
    state(c).emitters[std::to_string(c.self->id) + "|" + ascii_upper(c.string(1))] = boolean(c, 2);
    return 0;
}

int m_play_cinematic_engine_flyby(Call& c) {  // no contract string: arguments recorded as given
    record(c, PresentationOp::ObjectPlayCinematicEngineFlyby, true);
    return 0;
}

// ---------------------------------------------------------------- movies / effects (blocking)

int g_play_bink_movie(Call& c) {
    if (!c.has(1)) return c.script_error_stop("LuaPlayBinkMovie -- Expected type name for parameter 1");
    if (!c.is_string(1)) return c.script_error_stop("LuaPlayBinkMovie -- Expected type string for parameter 1");
    PresentationLog& log = log_of(c);
    PresentationEvent& e = record(c, PresentationOp::PlayBinkMovie);
    PresentationState& s = log.mutable_state();
    if (s.movie_block) log.finish_block(s.movie_block, frame_of(c));  // [inferred] one movie at a time
    e.block = log.open_block(frame_of(c) + log.config().movie_frames);
    s.movie = std::string(c.string(1));
    s.movie_block = e.block;
    return push_block(c, e.block);
}

int g_stop_bink_movie(Call& c) {
    PresentationLog& log = log_of(c);
    record(c, PresentationOp::StopBinkMovie);
    PresentationState& s = log.mutable_state();
    if (s.movie_block) log.finish_block(s.movie_block, frame_of(c));
    s.movie.clear();
    s.movie_block = 0;
    return 0;
}

int g_play_lightning_effect(Call& c) {
    const char* n = "Play_Lightning_Effect";
    if (!need_count(c, n, 3) || !need_string(c, n, 1)) return 0;
    for (int i = 2; i <= 3; ++i)
        if (!engine_ud(c, i)) return c.script_error_stop("%s -- invalid type for parameter %d. Expected position of some sort.", n, i);
    PresentationLog& log = log_of(c);
    PresentationEvent& e = record(c, PresentationOp::PlayLightningEffect);
    append_position(c, e, 2);  // the end (param 2) then the start (param 3), read once at the call (a moving bone is not tracked)
    append_position(c, e, 3);
    const PresentationConfig& cfg = log.config();
    const uint32_t frames = cfg.lightning_frames_of ? cfg.lightning_frames_of(c.string(1)) : cfg.lightning_frames;
    // #51 t03: a Replace_Faded effect never finishes (no wrap past the frame counter).
    const uint32_t start = frame_of(c);
    e.block = log.open_block(frames >= kLightningNeverEnds - start ? kLightningNeverEnds : start + frames);
    return push_block(c, e.block);
}

// ---------------------------------------------------------------- UI

int g_game_message(Call& c) {
    if (!need_count(c, "Game_Message", 1) || !need_string(c, "Game_Message", 1)) return 0;
    record(c, PresentationOp::GameMessage);
    return 0;
}

int g_remove_all_text(Call& c) {
    record(c, PresentationOp::RemoveAllText);
    return 0;
}

// [inferred] shows the mission-failed retry dialog; no parameters.
int g_activate_retry_dialog(Call& c) {
    record(c, PresentationOp::ActivateRetryDialog);
    state(c).retry_dialog = true;
    return 0;
}

// Owned by other families: GameObjectWrapper.Highlight / Highlight_Small (objects: per-object script
// state), Add_Planet_Highlight / Remove_Planet_Highlight (story).

// GUI_*: (component name, ...). Count and the documented parameter types are checked; the rest is
// recorded for the UI step.
struct GuiSpec {
    const char* name;
    PresentationOp op;
    int count;
    int typed;         // 0 = no second typed parameter
    char type;         // 'b' bool, 'f' float, 's' string
    const char* what;  // expected-type text
};

int gui(Call& c, const GuiSpec& g) {
    if (!need_count(c, g.name, g.count) || !need_string(c, g.name, 1)) return 0;
    if (g.typed) {
        const bool ok = g.type == 'b' ? is_bool(c, g.typed) : g.type == 'f' ? c.is_number(g.typed) : c.is_string(g.typed);
        if (!ok) return c.script_error_stop("%s -- invalid type for parameter %d. Expected %s.", g.name, g.typed, g.what);
    }
    record(c, g.op);
    return 0;
}

// The count each one takes (need_count), for the binding table (gen_bindings.py does not read the macro):
// binding-args: GUI_Button_Icon 6 6
// binding-args: GUI_Component_Blink 4 4
// binding-args: GUI_Component_Color 5 5
// binding-args: GUI_Component_Enable 2 2
// binding-args: GUI_Component_Flash 4 4
// binding-args: GUI_Component_Play_Anim 4 4
// binding-args: GUI_Component_Stop_Anim 1 1
// binding-args: GUI_Component_Stop_Flash 1 1
// binding-args: GUI_Component_Text 2 2
// binding-args: GUI_Component_Visibility 2 2
// binding-args: GUI_Text_Color 5 5
#define ALAMO_GUI(fn, name, op, count, typed, type, what) \
    int fn(Call& c) { return gui(c, GuiSpec{name, PresentationOp::op, count, typed, type, what}); }
ALAMO_GUI(g_gui_button_icon, "GUI_Button_Icon", GuiButtonIcon, 6, 3, 'f', "float")
ALAMO_GUI(g_gui_blink, "GUI_Component_Blink", GuiComponentBlink, 4, 2, 'b', "bool")
ALAMO_GUI(g_gui_color, "GUI_Component_Color", GuiComponentColor, 5, 2, 'f', "float")
ALAMO_GUI(g_gui_enable, "GUI_Component_Enable", GuiComponentEnable, 2, 2, 'b', "bool")
ALAMO_GUI(g_gui_flash, "GUI_Component_Flash", GuiComponentFlash, 4, 2, 'b', "bool")
ALAMO_GUI(g_gui_play_anim, "GUI_Component_Play_Anim", GuiComponentPlayAnim, 4, 2, 's', "string for animation name")
ALAMO_GUI(g_gui_stop_anim, "GUI_Component_Stop_Anim", GuiComponentStopAnim, 1, 0, 's', "")
ALAMO_GUI(g_gui_stop_flash, "GUI_Component_Stop_Flash", GuiComponentStopFlash, 1, 0, 's', "")
ALAMO_GUI(g_gui_text, "GUI_Component_Text", GuiComponentText, 2, 2, 's', "text id string")
ALAMO_GUI(g_gui_visibility, "GUI_Component_Visibility", GuiComponentVisibility, 2, 2, 'b', "bool")
ALAMO_GUI(g_gui_text_color, "GUI_Text_Color", GuiTextColor, 5, 2, 'f', "float")
#undef ALAMO_GUI

constexpr BindingKind G = BindingKind::Global;
constexpr BindingKind M = BindingKind::Method;

constexpr detail::ImplEntry kImpl[] = {
    // camera / cinematics
    {G, "", "Start_Cinematic_Camera", g_start_cinematic_camera},
    {G, "", "End_Cinematic_Camera", g_end_cinematic_camera},
    {G, "", "Start_Cinematic_Mode", g_start_cinematic_mode},
    {G, "", "End_Cinematic_Mode", g_end_cinematic_mode},
    {G, "", "Set_Cinematic_Camera_Key", g_set_camera_key},
    {G, "", "Set_Cinematic_Target_Key", g_set_target_key},
    {G, "", "Transition_Cinematic_Camera_Key", g_transition_camera_key},
    {G, "", "Transition_Cinematic_Target_Key", g_transition_target_key},
    {G, "", "Transition_To_Tactical_Camera", g_transition_to_tactical},
    {G, "", "Point_Camera_At", g_point_camera_at},
    {G, "", "Scroll_Camera_To", g_scroll_camera_to},
    {G, "", "Camera_To_Follow", g_camera_to_follow},
    {G, "", "Rotate_Camera_By", g_rotate_camera_by},
    {G, "", "Rotate_Camera_To", g_rotate_camera_to},
    {G, "", "Zoom_Camera", g_zoom_camera},
    {G, "", "Cinematic_Zoom", g_cinematic_zoom},
    {G, "", "Set_Cinematic_Environment", g_set_cinematic_environment},
    {G, "", "Set_New_Environment", g_set_new_environment},
    {G, "", "Promote_To_Space_Cinematic_Layer", g_promote_to_space_cinematic_layer},
    {G, "", "Do_End_Cinematic_Cleanup", g_do_end_cinematic_cleanup},
    // screen
    {G, "", "Fade_Screen_In", g_fade_screen_in},
    {G, "", "Fade_Screen_Out", g_fade_screen_out},
    {G, "", "Fade_On", g_fade_on},
    {G, "", "Fade_Off", g_fade_off},
    {G, "", "Letter_Box_In", g_letter_box_in},
    {G, "", "Letter_Box_Out", g_letter_box_out},
    {G, "", "Letter_Box_On", g_letter_box_on},
    {G, "", "Letter_Box_Off", g_letter_box_off},
    {G, "", "Lock_Controls", g_lock_controls},
    {G, "", "Cancel_Fast_Forward", g_cancel_fast_forward},
    {G, "", "Enable_Fog", g_enable_fog},
    {G, "", "Enable_Distance_Fog", g_enable_distance_fog},
    // audio
    {G, "", "Allow_Localized_SFX", g_allow_localized_sfx},
    {G, "", "Play_Music", g_play_music},
    {G, "", "Stop_All_Music", g_stop_all_music},
    {G, "", "Resume_Mode_Based_Music", g_resume_mode_based_music},
    {G, "", "Stop_All_Speech", g_stop_all_speech},
    {G, "", "Master_Volume_Restore", g_master_volume_restore},
    {G, "", "Weather_Audio_Pause", g_weather_audio_pause},
    {M, "LuaSFXCommandsClassClass", "Allow_Ambient_VO", m_allow_ambient_vo},
    {M, "LuaSFXCommandsClassClass", "Allow_Enemy_Sighted_VO", m_allow_enemy_sighted_vo},
    {M, "LuaSFXCommandsClassClass", "Allow_HUD_VO", m_allow_hud_vo},
    {M, "LuaSFXCommandsClassClass", "Allow_Localized_SFXEvents", m_allow_localized_sfx_events},
    {M, "LuaSFXCommandsClassClass", "Allow_Unit_Reponse_VO", m_allow_unit_response_vo},
    {M, "GameObjectWrapper", "Play_SFX_Event", m_play_sfx_event},
    {M, "GameObjectWrapper", "Stop_SFX_Event", m_stop_sfx_event},
    // object effects
    {G, "", "Hide_Sub_Object", g_hide_sub_object},
    {G, "", "Resume_Hyperspace_In", g_resume_hyperspace_in},
    {M, "GameObjectWrapper", "Attach_Particle_Effect", m_attach_particle_effect},
    {M, "GameObjectWrapper", "Cinematic_Hyperspace_In", m_cinematic_hyperspace_in},
    {M, "GameObjectWrapper", "In_End_Cinematic", m_in_end_cinematic},
    {M, "GameObjectWrapper", "Show_Emitter", m_show_emitter},
    {M, "GameObjectWrapper", "Play_Cinematic_Engine_Flyby", m_play_cinematic_engine_flyby},
    // movies / effects
    {G, "", "Play_Bink_Movie", g_play_bink_movie},
    {G, "", "Stop_Bink_Movie", g_stop_bink_movie},
    {G, "", "Play_Lightning_Effect", g_play_lightning_effect},
    // UI
    {G, "", "Game_Message", g_game_message},
    {G, "", "Remove_All_Text", g_remove_all_text},
    {G, "", "Activate_Retry_Dialog", g_activate_retry_dialog},
    {G, "", "GUI_Button_Icon", g_gui_button_icon},
    {G, "", "GUI_Component_Blink", g_gui_blink},
    {G, "", "GUI_Component_Color", g_gui_color},
    {G, "", "GUI_Component_Enable", g_gui_enable},
    {G, "", "GUI_Component_Flash", g_gui_flash},
    {G, "", "GUI_Component_Play_Anim", g_gui_play_anim},
    {G, "", "GUI_Component_Stop_Anim", g_gui_stop_anim},
    {G, "", "GUI_Component_Stop_Flash", g_gui_stop_flash},
    {G, "", "GUI_Component_Text", g_gui_text},
    {G, "", "GUI_Component_Visibility", g_gui_visibility},
    {G, "", "GUI_Text_Color", g_gui_text_color},
};

}  // namespace

std::span<const detail::ImplEntry> detail::impl_presentation() { return kImpl; }

// N1: the IsFinished / Result closures of a block status table (push_block); a script waiting in BlockOnCommand keeps one.
std::span<const detail::NamedCFunction> detail::runtime_cfunctions_presentation() {
    static const NamedCFunction fns[] = {{"~presentation.block_is_finished", block_is_finished},
                                         {"~presentation.block_result", block_result}};
    return fns;
}

}  // namespace alamo::lua
