#include "alamo/render/jam_fx.hpp"

#include <algorithm>
#include <cmath>
#include "alamo/assets/blob_quad.hpp"

#include "alamo/core/ascii.hpp"
#include "alamo/core/log.hpp"

namespace alamo::render {

namespace {

uint8_t byte_of(float f) {
    const float c = std::isfinite(f) ? std::clamp(f, 0.0f, 1.0f) : 1.0f;
    return static_cast<uint8_t>(std::lround(c * 255.0f));
}

std::string model_key(const std::string& material, const float (&color)[4]) {
    std::string k = ascii_lower(material);
    k.push_back('|');
    for (float c : color) {
        k += std::to_string(static_cast<unsigned>(byte_of(c)));
        k.push_back(',');
    }
    return k;
}

}  // namespace

bool jam_blob_visible(const SnapshotJammer& j, const SnapshotObject* jammer) {
    if (!jammer) return false;
    if (!(j.radius > 0.0f) || !std::isfinite(j.radius)) return false;
    if ((jammer->flags & (kSnapDying | kSnapContained | kSnapCorpse)) != 0 || !(jammer->fade > 0.0f)) return false;
    if (j.allied) return true;
    return j.show_to_enemies && (jammer->flags & kSnapFogHidden) == 0;
}

std::vector<JamBlob> jam_blobs(const InterpolatedFrame& frame) {
    std::vector<JamBlob> out;
    for (const SnapshotJammer& j : frame.current().jamming.jammers) {
        const auto it = std::lower_bound(frame.objects.begin(), frame.objects.end(), j.id,
                                         [](const SnapshotObject& o, objects::ObjectId v) { return o.id < v; });
        const SnapshotObject* o = it != frame.objects.end() && it->id == j.id ? &*it : nullptr;
        if (!o || !jam_blob_visible(j, o)) continue;  // o is dereferenced below; jam_blob_visible also refuses null
        JamBlob b;
        b.jammer = j.id;
        b.center = o->position;
        b.half_size = j.radius;
        b.material = j.blob_material;
        for (size_t k = 0; k < 4; ++k) b.color[k] = j.blob_color[k];
        out.push_back(std::move(b));
    }
    return out;
}

std::shared_ptr<assets::ModelAsset> jam_blob_model(const terrain::ShadowBlobMaterial& material, const float (&color)[4]) {
    auto m = assets::blob_quad("JAM_BLOB_" + material.name);
    assets::MaterialRef& mat = m->submeshes.front().material;
    mat.effect = "MeshAlpha.fx";  // ALPHA blend, MODULATE2X texture x lit diffuse (ABILITY_VISUALS 3: the blob material is ALPHA)
    assets::MaterialParam tex;
    tex.name = "BaseTexture";
    tex.type = assets::ParamType::Texture;
    tex.texture = material.texture.empty() ? std::string(kJamBlobFallbackTexture) : material.texture;
    mat.params.push_back(std::move(tex));
    assets::MaterialParam diffuse;
    diffuse.name = "Diffuse";
    diffuse.type = assets::ParamType::Float4;
    diffuse.value = {color[0], color[1], color[2], color[3]};
    mat.params.push_back(std::move(diffuse));
    return m;
}

Instance jam_blob_instance(const GpuModel& model, const JamBlob& blob) {
    Instance in;
    in.model = &model;
    in.transform = assets::Mat3x4{};
    const float r = blob.half_size > 0.0f ? blob.half_size : 1.0f;
    in.transform.m[0][0] = r;
    in.transform.m[1][1] = r;
    in.transform.m[2][2] = r;
    in.transform.m[0][3] = blob.center.x;
    in.transform.m[1][3] = blob.center.y;
    in.transform.m[2][3] = blob.center.z + kJamBlobLift;
    return in;
}

uint32_t JamBlobModels::build(Renderer& renderer, const TextureSource& textures, const InterpolatedFrame& frame,
                              const std::function<float(float, float)>& ground, std::vector<Instance>& out) {
    const std::vector<JamBlob> blobs = jam_blobs(frame);
    return build_blobs(renderer, textures, blobs, ground, out);
}

uint32_t JamBlobModels::build_blobs(Renderer& renderer, const TextureSource& textures, std::span<const JamBlob> list,
                                    const std::function<float(float, float)>& ground, std::vector<Instance>& out) {
    uint32_t n = 0;
    for (JamBlob b : list) {
        const std::string key = model_key(b.material, b.color);
        auto it = models_.find(key);
        if (it == models_.end()) {
            auto e = std::make_unique<Entry>();
            terrain::ShadowBlobMaterial mat;
            mat.name = b.material;
            mat.mode = terrain::RenderMode::Alpha;
            const std::string want = ascii_lower(b.material);
            for (const terrain::ShadowBlobMaterial& m : materials_)
                if (ascii_lower(m.name) == want) {
                    mat = m;
                    break;
                }
            std::string err;
            e->ok = renderer.upload_model(jam_blob_model(mat, b.color), textures, e->model, nullptr, &err);
            if (!e->ok) log::warnf("render", "jam blob '%s': %s", b.material.c_str(), err.c_str());
            it = models_.emplace(key, std::move(e)).first;
        }
        Entry& e = *it->second;
        if (!e.ok) continue;
        renderer.make_resident(e.model);
        if (ground) b.center.z = ground(b.center.x, b.center.y);
        out.push_back(jam_blob_instance(e.model, b));
        ++n;
    }
    return n;
}

void JamBlobModels::shutdown(Renderer& renderer) {
    for (auto& [key, e] : models_)
        if (e) renderer.destroy_model(e->model);  // a failed upload may have left part of the model
    models_.clear();
}

}  // namespace alamo::render
