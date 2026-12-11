#include "alamo/ui/selection_blob.hpp"

#include "alamo/assets/blob_quad.hpp"

namespace alamo::ui {

std::shared_ptr<assets::ModelAsset> selection_blob_model(const terrain::ShadowBlobMaterial& material) {
    auto m = assets::blob_quad("SELECTION_BLOB_" + material.name);
    assets::MaterialRef& mat = m->submeshes.front().material;
    auto tex = [](const char* name, const std::string& file) {
        assets::MaterialParam p;
        p.name = name;
        p.type = assets::ParamType::Texture;
        p.texture = file;
        return p;
    };
    if (!material.shader.empty()) {
        mat.effect = material.shader;
        mat.params.push_back(tex("Texture0", material.texture));
        if (!material.texture2.empty()) mat.params.push_back(tex("Texture1", material.texture2));
    } else {
        mat.params.push_back(tex("BaseTexture", material.texture));
    }
    return m;
}

render::Instance selection_blob_instance(const render::GpuModel& model, const SelectionBlob& blob) {
    render::Instance in;
    in.model = &model;
    in.transform = assets::Mat3x4{};
    const float r = blob.radius > 0.0f ? blob.radius : 1.0f;
    in.transform.m[0][0] = r;
    in.transform.m[1][1] = r;
    in.transform.m[2][2] = r;
    in.transform.m[0][3] = blob.center.x;
    in.transform.m[1][3] = blob.center.y;
    in.transform.m[2][3] = blob.center.z + kSpaceBlobLift;
    in.light_scale.w = blob.alpha;
    return in;
}

terrain::ShadowBlob selection_ground_blob(const SelectionBlob& blob, uint32_t material) {
    terrain::ShadowBlob b;
    const float r = blob.radius > 0.0f ? blob.radius : 1.0f;
    b.position[0] = blob.center.x;
    b.position[1] = blob.center.y;
    b.rotation = 0.0f;
    b.width = b.height = 2.0f * r;
    b.intensity = blob.alpha;
    // #731 Selection_Blob_RGBA -> the ground blob's colour (0x12f3e0 +0xb8..+0xc4 [H]); the material's mode applies it.
    b.color[0] = blob.color.r / 255.0f;
    b.color[1] = blob.color.g / 255.0f;
    b.color[2] = blob.color.b / 255.0f;
    b.color[3] = blob.color.a / 255.0f;
    b.material = material;
    return b;
}

}  // namespace alamo::ui
