#include "bind_objects_internal.hpp"

namespace alamo::lua {

using namespace object_bindings;

namespace object_bindings {

// ---------------------------------------------------------------- direct state changes

// The live members of a TEAM container (store container links, insertion order).
std::vector<ObjectHandle> team_members(const objects::ObjectStore& st, ObjectHandle team) {
    std::vector<ObjectHandle> members;
    for (const ObjectHandle h : detail::script_objects(st))
        if (st.alive(h) && st.container(h) == team) members.push_back(h);
    return members;
}

// Despawn() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §GameObjectWrapper.Despawn) [H]: a dead wrapper warns (the dispatcher); an
// object with a TEAM behaviour despawns its members (last member first) instead of itself (legacy docs/re/OBJECT_RUNTIME.md §3);
// otherwise the plain removal, no death effects. Retail first detaches the game-scoring manager so the removal is no loss
// or kill; the port has no game-scoring system, so nothing counts it.
int m_despawn(Call& c) {
    objects::ObjectStore* st = store(c);
    const ObjectHandle self = self_object(c);
    if (st->has_behavior(self, objects::beh::Team)) {
        const std::vector<ObjectHandle> members = team_members(*st, self);
        for (auto it = members.rbegin(); it != members.rend(); ++it) destroy_object(c, *it);  // the host's removal
        return 0;
    }
    destroy_object(c, self);  // the host's removal when it keeps membership (galactic: GalacticSim)
    return 0;
}

// Take_Damage(amount, [hardpoint type name]) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Take_Damage) [H]: the argument count is
// tested before the dead wrapper (warning, nothing). Damage kind 0 (OBJECT_SCRIPTS §6.1 step 4), which passes
// invulnerability (TACTICAL_COMBAT §3.6 step 3), so Make_Invulnerable does not stop it. A TEAM container passes
// the full amount to each member, first to last, and takes none itself. Without a name, a host damage system
// (ObjectBridge::take_damage: a tactical battle's combat) takes it when it knows the object; a battle's bridge
// (battle_lifecycle) refuses any other object; [port] other hosts: a direct health change; Cannot_Be_Killed:
// health stops at min(current, 1); <= 0 destroys. A name is looked up in the global
// HardPoint type table (ASCII case-insensitive, R1_T01_HARDPOINT_RUN); not there: "unknown hard point" and no damage;
// else it goes to the host's hardpoint record (ObjectBridge::take_hardpoint_damage; none: no damage - hardpoints are
// records, not objects). [L] What retail does with a known name the victim does not carry is not read; the host decides.
void damage_one(Call& c, ObjectHandle target, float amount, const std::string* hardpoint) {
    objects::ObjectStore* st = store(c);
    const ScriptObjectState& s = state_of(c, st->id(target));
    const ObjectBridge* b = bridge(c);
    if (hardpoint) {
        if (b && b->take_hardpoint_damage) (void)b->take_hardpoint_damage(target, amount, s.cannot_be_killed, *hardpoint);
        return;
    }
    if (b && b->take_damage && b->take_damage(target, amount, s.cannot_be_killed)) return;
    if (b && b->battle_lifecycle) return;  // not a live combat unit of the battle: no damage (no bare store write)
    const float cur = st->health(target);
    float next = cur - amount;
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = st->type(target);
    const float max = (ty && t < ty->columns().tactical_health.size()) ? ty->columns().tactical_health[t] : 0.0f;
    if (max > 0.0f && next > max) next = max;
    if (next <= 0.0f) {
        if (s.cannot_be_killed) {
            st->set_health(target, cur < 1.0f ? cur : 1.0f);
            return;
        }
        st->set_health(target, 0.0f);
        st->destroy(target);
        return;
    }
    st->set_health(target, next);
}
int m_take_damage(Call& c) {
    if (c.nargs < 1 || c.nargs > 2)
        return c.script_error_stop("GameObjectWrapper::Take_Damage -- invalid number of parameters.  Expected 1 or 2, got %d.", c.nargs);
    if (!detail::object_alive(*c.vm, *c.self)) return c.script_warning("GameObjectWrapper::Take_Damage -- this object is dead!");
    if (!c.is_number(1)) return c.script_error_stop("GameObjectWrapper::Take_Damage -- invalid type for parameter 1.  Expected number.");
    if (c.nargs == 2 && !c.is_string(2))
        return c.script_error_stop("GameObjectWrapper::Take_Damage -- invalid type for parameter 2.  Expected string.");
    objects::ObjectStore* st = store(c);
    const ObjectHandle self = self_object(c);
    std::string name;
    if (c.nargs == 2) {
        const objects::GameObjectTypes* hty = types(c);
        bool known = false;
        if (hty)
            for (const std::string_view n : hty->hardpoint_names())
                if (ascii_iequals(n, c.string(2))) {
                    name = std::string(n);  // the record's own name goes on as the hit name
                    known = true;
                    break;
                }
        if (!known) return c.script_error_stop("GameObjectWrapper::Take_Damage -- unknown hard point %s.", std::string(c.string(2)).c_str());
    }
    const float amount = static_cast<float>(c.number(1));
    const std::string* hp = c.nargs == 2 ? &name : nullptr;
    if (st->has_behavior(self, objects::beh::Team)) {
        for (const ObjectHandle m : team_members(*st, self))
            if (st->alive(m)) damage_one(c, m, amount, hp);
        return 0;
    }
    damage_one(c, self, amount, hp);
    return 0;
}

int m_teleport(Call& c) {
    if (c.nargs != 1) return c.script_error_stop("GameObjectWrapper::Teleport -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    Vec3 p{};
    if (position_arg(c, 1, p) != PosArg::Ok)
        return c.script_error_stop("GameObjectWrapper:: Teleport -- unable to deduce a position from parameter 1.");
    // q6 t12 (L1_S4_REMAINING §3.4 "Teleport", 0x5819e0 -> 0x3abb80): the unit's locomotor / transform move, not only the
    // store position. A host with the tactical teleport (ScriptMovementHooks::teleport: store + movement + combat +
    // trees) takes it, the facing kept; otherwise the store position alone.
    objects::ObjectStore* st = store(c);
    const ObjectHandle self = self_object(c);
    if (const ObjectBridge* b = bridge(c); b && b->script_hooks && b->script_hooks->teleport) {
        b->script_hooks->teleport(self, p, st->facing(self));
        return 0;
    }
    st->set_position(self, p);
    return 0;
}

// Teleport_And_Face(object) (L1_S4_REMAINING §3.4, 0x581ac0): Teleport's move to the target's position, then the
// facing and orientation := the target's (+0x84, +0x90). A host with the tactical teleport takes the move with the
// target's facing (ScriptMovementHooks::teleport: store, movement, combat, trees); otherwise the store position and
// facing. [port] The skip of the facing copy while the object has +0x3a0 bit 0x10 (L1_S4_REMAINING §3.4; ABILITIES_HARDPOINTS
// reads that bit as "weapons disabled / stunned") is not modelled: the port has no such object flag. Like Teleport, the
// garrison eject step of 0x5819e0 is not done.
int m_teleport_and_face(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Teleport_And_Face -- invalid number of parameters.  Expected 1, got %d.", c.nargs);
    if (c.userdata(1, cls_position()))
        return c.script_error_stop("GameObjectWrapper:: Teleport_And_Face -- Expected game object for parameter 1, got position instead.");
    const Ud* t = c.userdata(1, detail::cls_game_object());
    if (!t) return c.script_error_stop("GameObjectWrapper:: Teleport_And_Face -- Expected game object for parameter 1.");
    if (!detail::object_alive(*c.vm, *t))
        return c.script_error_stop("GameObjectWrapper::Teleport_And_Face -- Invalid game object given for parameter 1.");
    objects::ObjectStore* st = store(c);
    const ObjectHandle self = self_object(c);
    const ObjectHandle th = detail::object_handle(*t);
    const Vec3 to = st->position(th);
    const Vec3 face = st->facing(th);
    if (const ObjectBridge* b = bridge(c); b && b->script_hooks && b->script_hooks->teleport) {
        b->script_hooks->teleport(self, to, face);
        return 0;
    }
    st->set_position(self, to);
    st->set_facing(self, face);
    return 0;
}

// Face_Immediate(target) (0x576110 -> 0x394440, STORYB_T17_HIDDEN_UNITS §5 [H]): the orientation snaps to the target's
// direction, yaw 0 when the target has the same x and y; on a battle host the movement heading and the combat facing
// too (ScriptMovementHooks::face_immediate), orders and paths untouched. [port] XY facing only (the pitch toward the
// target is not kept), a stunned unit is not skipped, and no terrain re-seat runs here (movement conforms each tick).
int m_face_immediate(Call& c) {
    if (c.nargs < 1) return c.script_error_stop("GameObjectWrapper::Face_Immediate -- Missing required position or gameobject parameter.");
    Vec3 p{};
    if (position_arg(c, 1, p) != PosArg::Ok)
        return c.script_error_stop("GameObjectWrapper::Face_Immediate -- could not extract a position from parameter 1.");
    objects::ObjectStore* st = store(c);
    const Vec3 from = st->position(self_object(c));
    const float dx = p.x - from.x, dy = p.y - from.y;
    const float len = dmath::sqrt(dx * dx + dy * dy);
    const Vec3 face = len > 0.0f ? Vec3{dx / len, dy / len, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};  // same x and y: yaw 0
    if (const ObjectBridge* b = bridge(c); b && b->script_hooks && b->script_hooks->face_immediate)
        b->script_hooks->face_immediate(self_object(c), face);
    else
        st->set_facing(self_object(c), face);
    return 0;
}

int m_change_owner(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Change_Owner -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    const Ud* p = player_arg(c, 1);
    if (!p) return c.script_error_stop("GameObjectWrapper::Change_Owner -- invalid type for parameter 1. Expected PlayerWrapper.");
    const ObjectBridge* b = bridge(c);
    if (b && b->change_owner)
        b->change_owner(self_object(c), p->id);
    else if (!(b && b->battle_lifecycle))  // a battle bridge without the hook refuses
        store(c)->set_owner(self_object(c), p->id);  // no host system caches owners: the store alone
    return 0;
}

int m_mark_parent_mode_object_for_death(Call& c) {
    const ObjectBridge* b = bridge(c);
    if (b && b->parent_store) objects::mark_parent_mode_object_for_death(*b->parent_store, *store(c), self_object(c));
    return 0;
}

// Boolean setters: fn(Call&, ScriptObjectState&, bool). `count_msg` = wrong count, `type_msg` = not a bool.
using BoolField = bool ScriptObjectState::*;
int set_bool(Call& c, BoolField field, const char* count_msg, const char* type_msg) {
    if (c.nargs != 1) return c.script_error_stop(count_msg, c.nargs);
    if (!is_bool(c, 1)) return c.script_error_stop("%s", type_msg);
    if (ScriptObjectState* s = edit_self(c)) s->*field = to_bool(c, 1);
    return 0;
}

#define ALAMO_BOOL_SETTER(fn, field, method, type_text)                                                         \
    int fn(Call& c) {                                                                                           \
        return set_bool(c, &ScriptObjectState::field,                                                           \
                        "GameObjectWrapper::" method " -- invalid number of parameters. Expected 1, got %d.", \
                        "GameObjectWrapper::" method " -- invalid type for parameter 1. Expected " type_text "."); \
    }
ALAMO_BOOL_SETTER(m_make_invulnerable_flag, invulnerable, "Make_Invulnerable", "boolean")
ALAMO_BOOL_SETTER(m_set_cannot_be_killed, cannot_be_killed, "Set_Cannot_Be_Killed", "boolean")
ALAMO_BOOL_SETTER(m_prevent_all_fire, prevent_all_fire, "Prevent_All_Fire", "boolean")
ALAMO_BOOL_SETTER(m_prevent_opportunity_fire_flag, prevent_opportunity_fire, "Prevent_Opportunity_Fire", "boolean")
ALAMO_BOOL_SETTER(m_suspend_locomotor, locomotor_suspended, "Suspend_Locomotor", "bool")
ALAMO_BOOL_SETTER(m_set_in_limbo, in_limbo, "Set_In_Limbo", "boolean")
ALAMO_BOOL_SETTER(m_set_check_contested_space_flag, contested_check_off, "Set_Check_Contested_Space", "boolean")
ALAMO_BOOL_SETTER(m_disable_capture, capture_disabled, "Disable_Capture", "boolean")
#undef ALAMO_BOOL_SETTER

// the stored flag, then the host's incognito write (ObjectBridge::opportunity_fire_changed).
int m_prevent_opportunity_fire(Call& c) {
    const int r = m_prevent_opportunity_fire_flag(c);
    if (r != 0 || c.nargs != 1 || !is_bool(c, 1)) return r;
    if (const ObjectBridge* b = bridge(c); b && b->opportunity_fire_changed) b->opportunity_fire_changed(self_object(c), to_bool(c, 1));
    return r;
}

// Set_Check_Contested_Space(b): the bit is stored inverted (ScriptObjectState::contested_check_off).
int m_set_check_contested_space(Call& c) {
    const int r = m_set_check_contested_space_flag(c);
    if (r != 0 || c.nargs != 1 || !is_bool(c, 1)) return r;
    if (ScriptObjectState* s = edit_self(c)) s->contested_check_off = !to_bool(c, 1);
    return r;
}

// q6 (OBJECT_SCRIPTS §10.2): the stored flag, then the host's INVULNERABLE behaviour (ObjectBridge::invulnerable_changed).
int m_make_invulnerable(Call& c) {
    const int r = m_make_invulnerable_flag(c);
    if (r != 0) return r;
    if (const ObjectBridge* b = bridge(c); b && b->invulnerable_changed) b->invulnerable_changed(self_object(c), to_bool(c, 1));
    return r;
}

// Set_Garrison_Spawn: stores the flag like the other boolean setters, then tells the host (the stored
// flag's default does not match the original's enabled default, so the host is notified, not polled).
int m_set_garrison_spawn(Call& c) {
    const int r = set_bool(c, &ScriptObjectState::garrison_spawn,
                           "GameObjectWrapper::Set_Garrison_Spawn -- invalid number of parameters. Expected 1, got %d.",
                           "GameObjectWrapper::Set_Garrison_Spawn -- invalid type for parameter 1. Expected boolean.");
    if (c.nargs != 1 || !is_bool(c, 1)) return r;  // wrong count / type (a script error): nothing stored, the host is not told
    if (const ObjectBridge* b = bridge(c); b && b->garrison_spawn_changed)
        b->garrison_spawn_changed(self_object(c), to_bool(c, 1));
    return r;
}

int m_set_selectable(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Set_Selectable -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!is_bool(c, 1)) return c.script_error_stop("GameObjectWrapper::Set_Selectable -- invalid type for parameter 1. Expected boolean.");
    if (ScriptObjectState* s = edit_self(c)) s->selectable = to_bool(c, 1) ? 1 : 0;
    return 0;
}

int m_hide(Call& c) {
    if (c.nargs < 1) return c.script_error_stop("GameObjectWrapper::Hide -- Missing required boolean parameter.");
    if (!is_bool(c, 1)) return c.script_error_stop("GameObjectWrapper::Hide -- Expected bool parameter.");
    // q6 (OBJECT_SCRIPTS §10.3): without a model in this mode a script error (the script ends after its pass).
    if (const ObjectBridge* b = bridge(c); b && b->has_model && !b->has_model(self_object(c)))
        return c.script_error_stop("object %s has no model.", std::string(object_type_name(c, self_object(c))).c_str());
    if (ScriptObjectState* s = edit_self(c)) s->hidden = to_bool(c, 1);
    return 0;
}

int m_prevent_ai_usage(Call& c) {
    if (!is_bool(c, 1)) return c.script_error_stop("GameObjectWrapper::Prevent_AI_Usage -- Expected bool parameter.");
    if (ScriptObjectState* s = edit_self(c)) s->prevent_ai_usage = to_bool(c, 1);
    // q6 (OBJECT_SCRIPTS §10.1): the owner's AI free store. [port] the two error texts end where the spec quotes them.
    if (const ObjectBridge* b = bridge(c); b && b->prevent_ai_usage) {
        switch (b->prevent_ai_usage(self_object(c), to_bool(c, 1))) {
            case PreventAiResult::Done: break;
            case PreventAiResult::NoAiPlayer: c.script_warning("No AI Player active on the owner of this object."); break;
            case PreventAiResult::NoFreeStore: c.script_warning("No freestore exists for this AI Player."); break;
            case PreventAiResult::NoAiPresence: return c.script_error_stop("Owner has no AI presence in this mode.");
            case PreventAiResult::NotInitialised: return c.script_error_stop("Owner AI is not yet initialized.  Wait a frame.");
        }
    }
    return 0;
}

int highlight(Call& c, const char* method, bool small) {
    if (c.nargs < 1 || c.nargs > 2)
        return c.script_error_stop("GameObjectWrapper::%s -- invalid number of parameters. Expected 1 or 2.", method);
    if (!is_bool(c, 1)) return c.script_error_stop("GameObjectWrapper::%s -- invalid type for parameter 1. Expected boolean.", method);
    if (c.nargs == 2 && !c.is_number(2))
        return c.script_error_stop("GameObjectWrapper::%s -- invalid type for parameter 2. Expected number.", method);
    // storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §1 [H]): true makes an Object_Highlight[_Small] object in the target's
    // store, owned by the neutral player, at the target's position (+ (0, 0, zoffset) only for a model-less target, + the
    // type's Layer_Z_Adjust), attached to a target with a model (dies with it); a second true leaves the first effect
    // alive. false kills the held effect. A dead receiver does nothing.
    objects::ObjectStore* st = store(c);
    const ObjectHandle target = self_object(c);
    if (st && st->alive(target)) {
        const objects::GameObjectTypes* ty = types(c);
        ScriptObjectState* hs = edit_self(c);
        if (to_bool(c, 1)) {
            const TypeIndex ht = ty ? ty->raw().find(small ? "Object_Highlight_Small" : "Object_Highlight") : objects::kNone;
            const float z = c.nargs == 2 && !detail::object_has_model(c, target) ? static_cast<float>(c.number(2)) : 0.0f;
            if (const ObjectHandle e = detail::spawn_attached_effect(c, target, ht, detail::neutral_player_id(c), z, true); e && hs)
                hs->highlight_effect = st->id(e);
        } else {
            ObjectHandle e = hs && hs->highlight_effect != objects::kNoObjectId ? st->find(hs->highlight_effect) : ObjectHandle{};
            if (!st->alive(e) && ty)  // [port] the handle is not saved: after a load, the effect attached to the target
                for (const ObjectHandle h : st->all_objects())
                    if (st->alive(h) && st->attach_parent(h) == target &&
                        st->type(h) == ty->raw().find(small ? "Object_Highlight_Small" : "Object_Highlight")) {
                        e = h;
                        break;
                    }
            if (st->alive(e)) (void)destroy_object(c, e);
            if (hs) hs->highlight_effect = objects::kNoObjectId;
        }
    }
    if (ScriptObjectState* s = edit_self(c)) {
        (small ? s->highlighted_small : s->highlighted) = to_bool(c, 1);
        if (c.nargs == 2) s->highlight_offset = static_cast<float>(c.number(2));
        // the host draws the highlight (retail spawns the Object_Highlight[_Small] effect on the target,
        // legacy docs/re/STORY_PRESENTATION_LUA.md 5.1): receiver, on, z offset (default 0).
        PresentationEvent& e = detail::presentation_of(*c.vm).record(c.vm->frame, small ? PresentationOp::ObjectHighlightSmall : PresentationOp::ObjectHighlight);
        PresentationArg self;
        self.kind = PresentationArg::Kind::Object;
        self.id = c.self->id;
        PresentationArg on;
        on.kind = PresentationArg::Kind::Bool;
        on.b = to_bool(c, 1);
        PresentationArg z;
        z.kind = PresentationArg::Kind::Number;
        z.number = c.nargs == 2 ? c.number(2) : 0.0;
        e.args = {self, on, z};
    }
    return 0;
}
int m_highlight(Call& c) { return highlight(c, "Highlight", false); }
int m_highlight_small(Call& c) { return highlight(c, "Highlight_Small", true); }

// Override_Max_Speed(number | false) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Override_Max_Speed) [H]: only a call without an
// argument is an error; a number sets the override, false clears it, true and any other type do nothing (no message).
int m_override_max_speed(Call& c) {
    if (c.nargs < 1) return c.script_error_stop("GameObjectWrapper::Override_Max_Speed -- Expected a number or boolean parameter.");
    ScriptObjectState* s = edit_self(c);
    if (!s) return 0;
    if (c.is_number(1)) s->max_speed_override = static_cast<float>(c.number(1));
    else if (is_bool(c, 1) && !to_bool(c, 1)) s->max_speed_override = -1.0f;
    return 0;
}

int m_set_importance(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Set_Importance -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_number(1)) return c.script_error_stop("GameObjectWrapper::Set_Importance -- invalid type for parameter 1. Expected number.");
    if (ScriptObjectState* s = edit_self(c)) s->importance = detail::to_int(c.number(1));
    return 0;
}

int m_set_targeting_priorities(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Set_Targeting_Priorities - invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1))
        return c.script_error_stop("GameObjectWrapper::Set_Targeting_Priorities - invalid type for parameter 1. Expected string.");
#if ALAMO_LUA_HAVE_ABILITIES
    // OI lua: a combat unit of the battle gets the S8 per-unit override (TACTICAL_COMBAT 2.4, data pack +0x160: it wins
    // over the type's Targeting_Priority_Set). An unknown set name clears the override (the type's set again)
    // [inferred: the lookup result is stored as is]. The script state is not used for systems' objects.
    if (bool unit = false; lane_combat_unit(c, c.self->id, unit)) {  // the lane queues the override
        if (unit) {
            ObjectBridge* b = bridge(c);
            LaneWrite w;
            w.op = LaneWriteOp::PriorityOverride;
            w.owner = store(c)->owner(self_object(c));
            w.value = b->abilities ? b->abilities->combat().priority_set_index(c.string(1)) : -1;  // the set table is data
            w.ids = {c.self->id};
            if (b->lane_write) b->lane_write(w);
            return 0;
        }
    } else if (ObjectBridge* b = bridge(c); b && b->abilities && b->abilities->combat().has_unit(c.self->id)) {
        tactical::combat::CombatSystem& cs = b->abilities->combat();
        cs.set_priority_override(c.self->id, cs.priority_set_index(c.string(1)));
        return 0;
    }
#endif
    if (ScriptObjectState* s = edit_self(c)) s->targeting_priorities = std::string(c.string(1));
    return 0;
}

// Lock_Current_Orders (0x57cd40) / Unlock_Current_Orders (0x581fd0), A1_READINGS §28.9 item 4: one obj +0x3a8 movement
// lock counter. [port] The script's share is orders_locked; the ability system holds the Disable_Movement share; a
// Divert's forced move counts as locked while it runs (detail::movement_locked).
int32_t ability_movement_locks(Call& c, ObjectId id) {
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, id)) return a->immobilize_count(id);
#endif
    (void)c;
    (void)id;
    return 0;
}
// The type lists `token` in one of its behaviour lists (the locomotor kinds all share behaviour slot 0x01).
bool has_behavior_token(Call& c, ObjectHandle h, std::string_view token) {
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(h);
    if (!ty || t == objects::kNone) return false;
    // TacticalBehavior, also in this list before ref6 t01, is no type field (no schema row): it always read empty.
    for (const objects::ListTag* tag : {&objects::tags::Behavior, &objects::tags::LandBehavior, &objects::tags::SpaceBehavior,
                                        &objects::tags::GalacticBehavior, &objects::tags::DeployedBehavior})
        for (const std::string_view tok : ty->get(t, *tag))
            if (ascii_iequals(tok, token)) return true;
    return false;
}
// The owner check both bindings start with: false = return now (no owner: silently; not an AI player: the error).
bool lock_owner_ok(Call& c, const char* fn, const char* what) {
    const int32_t owner = store(c)->owner(self_object(c));
    if (owner < 0) return false;
#if ALAMO_LUA_PLAYERS
    // 0x2814d0 [port: "not human" - a player world without the setting treats every player as AI]
    if (const LuaPlayerWorld* w = c.vm->owner ? player_world(*c.vm->owner) : nullptr; w && w->is_human(owner)) {
        const std::string name(object_type_name(c, self_object(c)));
        c.script_error_stop("GameObjectWrapper::%s - object %s does not belong to an AI player; cannot %s.", fn, name.c_str(), what);
        return false;
    }
#else
    (void)fn;
    (void)what;
#endif
    return true;
}
// 0x3a8e50(h, 1) for the script: a script share unless locked (then the "already locked" warning).
void script_lock(Call& c, ObjectHandle h) {
    const ObjectId id = store(c)->id(h);
    if (detail::movement_locked(c, id)) {
        const std::string name(object_type_name(c, h));
        c.vm->message("SCRIPT WARNING: GameObjectWrapper::Lock_Current_Orders - " + name +
                      " is already locked.  Script cannot stack locks.");
        return;
    }
    if (ScriptObjectState* s = edit_state(c, id)) s->orders_locked = true;
    // cu8l t02 (CU8K_T02_T06_RE §3 rule 6): the counter went 0 -> 1 (nothing held the unit): the first lock's split / adopt.
    if (const ObjectBridge* b = bridge(c); b && b->script_hooks && b->script_hooks->movement_first_lock) b->script_hooks->movement_first_lock(h);
}
// 0x3a8e50(h, 0) for the script when locked, else the "is not locked" warning. [port] With no script share the
// ability's share is released (one counter in the original); a Divert's forced move has no count to release.
void script_unlock(Call& c, ObjectHandle h) {
    const ObjectId id = store(c)->id(h);
    const ObjectBridge* b = bridge(c);
    if (const ScriptObjectState* f = b ? b->find_state(id) : nullptr; f && f->orders_locked) {
        edit_state(c, id)->orders_locked = false;
        return;
    }
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, id); a && a->immobilize_count(id) > 0) {
        a->unlock_movement(id, ability_frame(c));
        return;
    }
#endif
    // s78n t06 review (A1_READINGS §28.9 item 4): a member locked by its hero clash - retail's decrement frees its movement
    // although +0x3b4 stays set (only the TEAM path reaches a clashing unit: Unlock on the hero itself is the error).
    if (b && b->script_hooks && b->script_hooks->release_hero_clash_lock && b->script_hooks->release_hero_clash_lock(h)) return;
    if (detail::movement_locked(c, id)) return;
    const std::string name(object_type_name(c, h));
    c.vm->message("SCRIPT WARNING: GameObjectWrapper::Unlock_Current_Orders - object " + name + " is not locked.");
}
int m_lock_current_orders(Call& c) {
    if (!lock_owner_ok(c, "Lock_Current_Orders", "lock")) return 0;
    objects::ObjectStore* st = store(c);
    const ObjectHandle self = self_object(c);
    if (!st->has_behavior(self, objects::beh::Locomotor)) {
        const std::string name(object_type_name(c, self));
        return c.script_error_stop("GameObjectWrapper::Lock_Current_Orders - %s is immobile; locking not supported.", name.c_str());
    }
    // A team that is not a land squad container (locomotor vf+0x230), outside space: lock each member.
    if (st->has_behavior(self, objects::beh::Team) && st->mode() != objects::ModeKind::Space &&
        !has_behavior_token(c, self, "LAND_TEAM_CONTAINER_LOCOMOTOR")) {
        for (const ObjectHandle m : contents_of(c, self)) script_lock(c, m);
        return 0;
    }
    // A squad member (LandTeamInfantry, vf+0x228) locks its container; no container: nothing.
    if (has_behavior_token(c, self, "LAND_TEAM_INFANTRY_LOCOMOTOR")) {
        if (const ObjectHandle box = container_of(c, self); box && st->alive(box)) script_lock(c, box);
        return 0;
    }
    script_lock(c, self);
    return 0;
}
int m_unlock_current_orders(Call& c) {
    if (!lock_owner_ok(c, "Unlock_Current_Orders", "unlock")) return 0;
    objects::ObjectStore* st = store(c);
    const ObjectHandle self = self_object(c);
    // s78n t06 (HERO_CLASH §3.8, A1_READINGS): obj +0x3b4 - the clash holds the lock; nothing is unlocked.
    if (const ObjectBridge* b = bridge(c); b && b->script_hooks && b->script_hooks->in_hero_clash && b->script_hooks->in_hero_clash(self)) {
        const std::string name(object_type_name(c, self));
        return c.script_error_stop("GameObjectWrapper::Unlock_Current_Orders - object %s is locked by a hero clash.  Cannot unlock.",
                                   name.c_str());
    }
    // Land mode with TEAM: unlock each member (the container itself stays as it is - the original's asymmetry).
    if (st->mode() == objects::ModeKind::Land && st->has_behavior(self, objects::beh::Team)) {
        for (const ObjectHandle m : contents_of(c, self)) script_unlock(c, m);
        return 0;
    }
    script_unlock(c, self);
    return 0;
}

}  // namespace object_bindings

namespace detail {
bool movement_locked(Call& c, ObjectId id) {
    if (ability_movement_locks(c, id) > 0) return true;
    const ObjectBridge* b = bridge(c);
    if (!b) return false;
    const ScriptHooks* hk = b->script_hooks;
    const objects::ObjectStore* st = store(c);
    // the clash's movement lock (HERO_CLASH §3.2); review: while its share is held (a TEAM Unlock releases it).
    if (hk && (hk->hero_clash_locked || hk->in_hero_clash)) {
        const ObjectHandle h = st->find(id);
        if (h && (hk->hero_clash_locked ? hk->hero_clash_locked(h) : hk->in_hero_clash(h))) return true;
    }
    std::function<bool(ObjectId, Vec3&)> goal;
    if (hk && hk->move_goal)
        goal = [hk, st](ObjectId i, Vec3& g) {
            const ObjectHandle h = st->find(i);
            return h && hk->move_goal(h, g);
        };
    return script_movement_locked(*b, id, goal);
}
}  // namespace detail

}  // namespace alamo::lua
