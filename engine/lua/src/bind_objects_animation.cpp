#include "bind_objects_internal.hpp"

namespace alamo::lua::object_bindings {

// ---------------------------------------------------------------- animation (R3, wave 2a)

#if ALAMO_LUA_HAVE_ANIM
// The mode's AnimWorld when it has a row for the object.
anim::AnimWorld* anim_world(Call& c, ObjectId id) {
    ObjectBridge* b = bridge(c);
    return (b && b->anim && b->anim->contains(id)) ? b->anim : nullptr;
}
// Default object -> world transform [port] (object_bridge.hpp): yaw of the facing, Scale_Factor, position.
// Facing = the model's nose; Alamo models face model -Y (render::object_transform): X = left, Y = -facing.
anim::Mat34 default_object_to_world(Call& c, ObjectHandle h) {
    const objects::ObjectStore* st = store(c);
    const Vec3 p = st->position(h), f = st->facing(h);
    float cs = 0.0f, sn = -1.0f;  // zero facing: the model as authored (facing -Y)
    const float len = dmath::sqrt(f.x * f.x + f.y * f.y);
    if (len > 0.0f) {
        cs = f.x / len;
        sn = f.y / len;
    }
    float k = 1.0f;
    const objects::GameObjectTypes* ty = types(c);
    if (ty && st->type(h) < ty->size()) {
        const float sf = ty->get(st->type(h), objects::tags::Scale_Factor);
        if (sf > 0.0f) k = sf;
    }
    anim::Mat34 m;
    m.m[0][0] = -sn * k;
    m.m[0][1] = -cs * k;
    m.m[0][2] = 0.0f;
    m.m[0][3] = p.x;
    m.m[1][0] = cs * k;
    m.m[1][1] = -sn * k;
    m.m[1][2] = 0.0f;
    m.m[1][3] = p.y;
    m.m[2][0] = 0.0f;
    m.m[2][1] = 0.0f;
    m.m[2][2] = k;
    m.m[2][3] = p.z;
    return m;
}
#endif

// Play_Animation(name, loop, [index]): recorded in the script state (presentation side) and, with an
// AnimWorld row, played: find_anim_type(name) (unknown name: nothing) + AnimWorld::play with blend 0.33 s,
// speed 1 (ANIM_PARTICLES §A.4 [H]); index absent -> 0 [M: the doc marks the default index M]. No RNG draw
// (the variant is explicit). Finished BlockingStatus.
int m_play_animation(Call& c) {
    if (c.nargs < 2 || c.nargs > 3)
        return c.script_error_stop("GameObjectWrapper::Play_Animation -- invalid number of parameters. Expected 2 or 3, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Play_Animation -- invalid type for parameter 1. Expected string.");
    if (!is_bool(c, 2)) return c.script_error_stop("GameObjectWrapper::Play_Animation -- invalid type for parameter 2. Expected boolean.");
    const int32_t index = (c.nargs == 3 && c.is_number(3)) ? detail::to_int(c.number(3)) : -1;
    if (ScriptObjectState* s = edit_self(c)) {
        s->animation = std::string(c.string(1));
        s->animation_loop = to_bool(c, 2);
        s->animation_index = index;
    }
#if ALAMO_LUA_HAVE_ANIM
    if (anim::AnimWorld* w = anim_world(c, c.self->id)) {
        anim::PlayRequest req;
        req.type = anim::find_anim_type(c.string(1));
        if (req.type != anim::kNoAnimType) {
            req.index = index > 0 ? static_cast<uint32_t>(index) : 0u;
            req.loop = to_bool(c, 2);
            req.blend_seconds = anim::kLuaPlayBlendSeconds;
            req.speed = 1.0f;
            const ObjectBridge* b = bridge(c);
            const uint64_t frame = (b && b->anim_frame) ? b->anim_frame() : static_cast<uint64_t>(c.vm->frame);
            w->play(c.self->id, req, nullptr, frame);
        }
    }
#endif
    return push_block(c, c.self->id, 0);
}

// Get_Bone_Position(bone) -> PositionWrapper: the host's bone_position hook, else AnimWorld::bone_world_position
// (bone looked up case-insensitively in the model's skeleton), else the object's position [port: unknown bone
// or no animation data].
int m_get_bone_position(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Get_Bone_Position -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Get_Bone_Position -- invalid type for parameter 1. Expected string.");
    const ObjectHandle self = self_object(c);
    const ObjectBridge* b = bridge(c);
    Vec3 out{};
    if (b && b->bone_position && b->bone_position(self, c.string(1), out)) {
        push_position(c.L, out);
        return 1;
    }
#if ALAMO_LUA_HAVE_ANIM
    if (const anim::AnimWorld* w = anim_world(c, c.self->id)) {
        const anim::AnimModel* m = w->model(c.self->id);
        const int32_t bone = (m && m->has_skeleton) ? m->skeleton.find(c.string(1)) : -1;
        if (bone >= 0) {
            anim::Mat34 to_world;
            if (!(b && b->object_to_world && b->object_to_world(self, to_world))) to_world = default_object_to_world(c, self);
            anim::Float3 p;
            if (w->bone_world_position(c.self->id, bone, to_world, p)) {
                push_position(c.L, {p.x, p.y, p.z});
                return 1;
            }
        }
    }
#endif
    push_position(c.L, store(c)->position(self));
    return 1;
}

}  // namespace alamo::lua::object_bindings
