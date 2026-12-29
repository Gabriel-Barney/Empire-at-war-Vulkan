#include "alamo/render/object_appearance.hpp"

#include <algorithm>

namespace alamo::render {

namespace {
void turn_turret(ObjectPose& pose, const assets::Skeleton& sk, const std::string& turret, const std::string& barrel,
                 float pitch, float yaw, std::vector<assets::Mat3x4>& storage) {
    if ((pitch == 0.0f && yaw == 0.0f) || (turret.empty() && barrel.empty())) return;
    const int32_t tb = turret.empty() ? -1 : sk.find(turret);
    const int32_t bb = barrel.empty() ? -1 : sk.find(barrel);
    if (turret_pose(sk, pose.bones, tb, bb, pitch, yaw, storage)) {
        pose.bones = storage;
        pose.turret = true;
    }
}
}  // namespace

ObjectPose PoseStorage::apply(const SnapshotObject& o, const SnapshotTypeInfo* type, const GpuModel& model,
                             std::span<const assets::Mat3x4> animation) {
    ObjectPose posed{animation};
    if (!type || !model.asset) return posed;
    const assets::Skeleton& sk = model.asset->skeleton;
    if (o.holster >= 0.0f && !type->holster_bone.empty()) {
        const float a = std::clamp(o.holster, 0.0f, 1.0f);
        assets::Mat3x4 tr;
        for (int k = 0; k < 3; ++k) {
            const float start = type->holster_holstered_at[k];
            tr.m[k][3] = start + (type->holster_drawn_at[k] - start) * a;
        }
        const int32_t hb = sk.find(type->holster_bone);
        // At 0 / 0 / 0 (FoC's drawn value) the animated pose stands.
        if ((tr.m[0][3] != 0.0f || tr.m[1][3] != 0.0f || tr.m[2][3] != 0.0f) &&
            bone_offset_pose(sk, posed.bones, hb, tr, holster)) {
            posed.bones = holster;
            posed.holster = true;
        }
    }
    turn_turret(posed, sk, type->turret_bone, type->barrel_bone, o.turret_pitch, o.turret_yaw, turret);
    return posed;
}

ObjectPose attachment_pose(const GpuModel& model, const HardpointLayout& layout, uint32_t h, size_t hardpoint_first,
                           std::span<const float> angles, std::span<const assets::Mat3x4> animation,
                           std::vector<assets::Mat3x4>& storage) {
    ObjectPose posed{animation};
    const size_t i = (hardpoint_first + h) * 2;
    if (model.asset && h < layout.turret_bone.size() && h < layout.barrel_bone.size() && i + 1 < angles.size())
        turn_turret(posed, model.asset->skeleton, layout.turret_bone[h], layout.barrel_bone[h],
                    angles[i], angles[i + 1], storage);
    return posed;
}

}  // namespace alamo::render
