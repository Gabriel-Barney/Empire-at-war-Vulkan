#include "alamo/render/object_appearance.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"

namespace alamo::render {

namespace {
// R3 muzzle bone test: named bone, else index, else every bone named Muzzle*.
bool muzzle_bone(const assets::Skeleton& sk, const SnapshotMuzzle& m, int32_t bone) {
    if (bone <= 0 || static_cast<size_t>(bone) >= sk.names.size()) return false;
    if (!m.bone.empty()) return sk.find(m.bone) == bone;
    if (m.bone_index >= 0) return m.bone_index == bone;
    return ascii_istarts_with(sk.names[static_cast<size_t>(bone)], "MUZZLE");
}

// The rules of ObjectMask, in its order. The hardpoint mask stays shared until one of them needs writable bytes.
struct MaskBuilder {
    const assets::ModelAsset& asset;
    const HardpointLayout* layout;      // null: not bound yet, so the proxies have no index
    std::span<const uint8_t> base;      // the hardpoint mask
    std::span<const uint8_t> defaults;  // the model's own mask, where the hardpoint mask does not cover the meshes
    ObjectMask& storage;
    MaskResult result{};

    template <typename Fn>
    void proxies(Fn visit) {
        if (!layout) return;
        for (size_t p = 0; p < asset.proxies.size() && p < layout->proxies; ++p) {
            const size_t index = layout->proxy_index(static_cast<uint32_t>(p));
            if (index < storage.combined.size()) visit(asset.proxies[p], storage.combined[index]);
        }
    }

    // Rules 2 to 5. The combined mask is used only if one of them changed something.
    void animated_meshes(const MaskInputs& inputs, bool stealth) {
        const auto bones = inputs.bones;
        const bool clip = !bones.empty() && bones.size() == asset.skeleton.names.size();
        const bool flashes = std::ranges::any_of(inputs.muzzles, [](const SnapshotMuzzle& m) { return m.hardpoint < 0; });
        if (!clip && !flashes && !stealth && inputs.hidden_meshes.empty()) return;

        auto& mask = storage.combined;
        mask.assign(base.begin(), base.end());
        if (mask.size() < asset.meshes.size()) {
            mask.resize(asset.meshes.size(), 0);
            std::copy_n(defaults.begin(), std::min(defaults.size(), mask.size()), mask.begin());
        }
        if (clip) {
            for (size_t i = 0; i < asset.meshes.size(); ++i) {
                const uint32_t bone = asset.meshes[i].attach_bone;
                if (bone < bones.size() && bones[bone] == 0 && !mask[i]) {
                    mask[i] = 1;
                    ++result.bone_hidden_meshes;
                }
            }
            proxies([&](const assets::Proxy& p, uint8_t& bit) {
                if (p.bone < bones.size() && !bones[p.bone] && !bit) {
                    bit = 1;
                    storage.use_combined = true;
                }
            });
        }
        for (const auto& muzzle : inputs.muzzles) {
            if (muzzle.hardpoint >= 0) continue;
            const auto flash = [&](uint32_t bone, uint8_t& bit) {
                if (bit && muzzle_bone(asset.skeleton, muzzle, static_cast<int32_t>(bone))) {
                    bit = 0;
                    ++result.muzzle_meshes;
                }
            };
            for (size_t i = 0; i < asset.meshes.size(); ++i) flash(asset.meshes[i].attach_bone, mask[i]);
            proxies([&](const assets::Proxy& p, uint8_t& bit) { flash(p.bone, bit); });
        }
        // [port: the swap is instant, while the tint spring still moves]
        if (stealth) {
            result.stealthed = true;
            for (size_t i = 0; i < asset.meshes.size(); ++i) {
                const auto& name = asset.meshes[i].name;
                if (ascii_icontains(name, "BASEMESH") && !mask[i]) {
                    mask[i] = 1;
                    ++result.bone_hidden_meshes;
                } else if (ascii_icontains(name, "STEALTH") && mask[i]) {
                    mask[i] = 0;
                    storage.use_combined = true;
                }
            }
            if (layout) result.stealth_hardpoints_hidden = hide_hardpoint_meshes(asset, *layout, mask);
        }
        for (size_t i = 0; !inputs.hidden_meshes.empty() && i < asset.meshes.size(); ++i) {
            if (mask[i]) continue;
            for (const auto& name : inputs.hidden_meshes) {
                if (!ascii_iequals(asset.meshes[i].name, name)) continue;
                mask[i] = 1;
                ++result.bone_hidden_meshes;
                ++result.script_hidden_meshes;
                break;
            }
        }
        if (result.bone_hidden_meshes || result.muzzle_meshes || result.stealth_hardpoints_hidden)
            storage.use_combined = true;
    }

    void script_proxies(EmitterOverride emitters, bool engine, std::string_view hidden_proxy) {
        if (!layout) return;
        if (engine) {
            emitters.show = static_cast<uint8_t>(emitters.show & ~0x03u);
            emitters.hide = static_cast<uint8_t>(emitters.hide & ~0x03u);
        }
        if (!(emitters.show | emitters.hide) && hidden_proxy.empty()) return;
        if (!storage.use_combined) storage.combined.assign(base.begin(), base.end());
        storage.use_combined = true;
        proxies([&](const assets::Proxy& p, uint8_t& bit) {
            if (emitters.show | emitters.hide) {
                const uint8_t g = particle_emitter_groups(p.name);
                const uint8_t want = (g & emitters.hide) ? uint8_t{1} : (g & emitters.show) ? uint8_t{0} : bit;
                if (bit != want) result.script_emitters = true;
                bit = want;
            }
            if (!hidden_proxy.empty() && !bit && ascii_iequals(p.name, hidden_proxy)) {
                bit = 1;
                ++result.hidden_proxies;
            }
        });
    }

    void shield(uint8_t look, const SnapshotTypeInfo* type) {
        if (!type) return;
        const bool generator = (look & kShieldLookBase) != 0;
        const bool down = (look & kShieldLookDown) && !type->shield_sub_mesh.empty();
        if (!generator && !down) return;
        auto& mask = storage.combined;
        if (!storage.use_combined) {
            const auto source = base.empty() ? defaults : base;
            mask.assign(source.begin(), source.end());
        }
        if (mask.size() < asset.meshes.size()) mask.resize(asset.meshes.size(), 0);
        for (size_t i = 0; i < asset.meshes.size(); ++i) {
            const auto& name = asset.meshes[i].name;
            uint8_t want = mask[i];
            if (generator && (ascii_iequals(name, "SHIELD") || ascii_iequals(name, "shield_cone")))
                want = (look & kShieldLookBaseOn) ? uint8_t{0} : uint8_t{1};
            if (down && ascii_iequals(name, type->shield_sub_mesh)) want = 1;
            if (mask[i] != want) ++result.shield_meshes;
            mask[i] = want;
        }
        storage.use_combined = true;
        if (generator) {
            const float* c = (look & kShieldLookUpgraded) ? type->shield_upgraded_color : type->shield_normal_color;
            result.shield_color = materials::float4{c[0], c[1], c[2], c[3]};
        }
    }

    // [port] Retail's group walk also recurses into Model_To_Attach models (0x266790 / 0x266630 [H]). The port makes no
    // particle systems for their proxies, so there is nothing to switch there.
    void glow(const SnapshotObject& o) {
        if (!layout) return;
        const EngineGlow g = engine_glow(o.engine_flags, o.engine_timer_frames, o.engine_speed_ratio, o.ability_active(9),
                                          (o.flags & kSnapDying) != 0, o.ability_active(43));  // TURBO, SPOILER_LOCK
        if (!g.applies) return;
        if (g.tint >= 0.0f) {
            storage.glow_color.assign(asset.proxies.size(), -1.0f);
            for (size_t i = 0; i < asset.proxies.size(); ++i)
                if (particle_glow_group(asset.proxies[i].name) & g.tint_group) storage.glow_color[i] = g.tint;
            storage.glow_seconds = g.tint_seconds;
        }
        if (!(g.hide | g.show)) return;
        if (!storage.use_combined) storage.combined.assign(base.begin(), base.end());
        proxies([&](const assets::Proxy& p, uint8_t& bit) {
            // Only ion stun may unhide a proxy. A destroyed engine's Hide_Engine_Particles stays.
            const uint8_t group = particle_glow_group(p.name);
            const uint8_t want = (group & g.hide) ? uint8_t{1} : (group & g.show & kGlowPi) ? uint8_t{0} : bit;
            if (bit != want) result.engine_glow_changed = true;
            bit = want;
        });
        if (result.engine_glow_changed) storage.use_combined = true;
    }
};
}  // namespace

MaskResult ObjectMask::apply(const SnapshotObject& o, const SnapshotTypeInfo* type, const GpuModel& model,
                             const HardpointVisibility& vis, const MaskInputs& inputs) {
    // The damage state's alternate applies only while the model has it (0x12dca0).
    if (o.alt <= 0 || o.alt <= model.max_alt) alt = o.alt;
    use_combined = false;
    glow_color.clear();
    glow_seconds = 0.0f;
    if (!model.asset) {
        MaskResult result;
        result.hidden = vis.mask();
        return result;
    }
    MaskBuilder mask{*model.asset, vis.layout(), vis.mask(), model.mesh_hidden, *this};
    const bool engine = (o.engine_flags & kEngineGlowUnit) != 0;
    mask.animated_meshes(inputs, (o.flags & kSnapStealthMeshes) != 0);
    mask.script_proxies(inputs.emitters, engine, inputs.hidden_proxy);
    mask.shield(o.shield_look, type);
    if (engine) mask.glow(o);
    mask.result.hidden = hidden(vis);
    return mask.result;
}

std::span<const uint8_t> attachment_mask(const GpuModel& model, uint32_t h, std::span<const SnapshotMuzzle> muzzles,
                                         std::vector<uint8_t>& storage, uint32_t& muzzle_meshes) {
    if (!model.asset) return {};
    bool initialized = false;
    const auto& asset = *model.asset;
    for (const auto& m : muzzles) {
        if (m.hardpoint != static_cast<int32_t>(h)) continue;
        for (size_t i = 0; i < asset.meshes.size(); ++i) {
            if (i >= model.mesh_hidden.size() || !model.mesh_hidden[i]) continue;
            if (!muzzle_bone(asset.skeleton, m, static_cast<int32_t>(asset.meshes[i].attach_bone))) continue;
            if (!initialized) {
                storage = model.mesh_hidden;
                storage.resize(asset.meshes.size(), 0);
                initialized = true;
            }
            if (storage[i]) ++muzzle_meshes;
            storage[i] = 0;
        }
    }
    return initialized ? std::span<const uint8_t>(storage) : std::span<const uint8_t>();
}

}  // namespace alamo::render
