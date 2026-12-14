#include "alamo/ui/hud_shell.hpp"

#include <algorithm>
#include <cstring>

#include "alamo/assets/model.hpp"
#include "alamo/assets/vertex_layout.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"

namespace alamo::ui {

int32_t shell_alt_index(std::string_view n) {
    // Last "_ALT" (any case) followed by digits only.
    for (size_t i = n.size(); i-- > 0;) {
        if (i + 4 > n.size()) continue;
        const std::string_view tag = n.substr(i, 4);
        const bool alt = tag[0] == '_' && (tag[1] == 'A' || tag[1] == 'a') && (tag[2] == 'L' || tag[2] == 'l') &&
                         (tag[3] == 'T' || tag[3] == 't');
        if (!alt) continue;
        const std::string_view digits = n.substr(i + 4);
        if (digits.empty() || digits.size() > 3) return -1;
        int32_t v = 0;
        for (char c : digits) {
            if (c < '0' || c > '9') return -1;
            v = v * 10 + (c - '0');
        }
        return v;
    }
    return -1;
}

ShellModelInfo shell_model_info(const assets::ModelAsset& model) {
    ShellModelInfo info;
    const assets::Skeleton& sk = model.skeleton;
    std::vector<int32_t> first_mesh(sk.size(), -1);
    for (size_t m = 0; m < model.meshes.size(); ++m) {
        const assets::MeshInfo& mi = model.meshes[m];
        ShellMesh sm;
        sm.name = mi.name;
        sm.bone = mi.attach_bone;
        sm.hidden = mi.hidden;
        sm.alt = shell_alt_index(mi.name);
        sm.min = {mi.file_bounds.min.x, mi.file_bounds.min.y};
        sm.max = {mi.file_bounds.max.x, mi.file_bounds.max.y};
        if (mi.attach_bone < first_mesh.size() && first_mesh[mi.attach_bone] < 0)
            first_mesh[mi.attach_bone] = static_cast<int32_t>(m);
        info.meshes.push_back(std::move(sm));
    }
    for (size_t b = 0; b < sk.size(); ++b) {
        if (sk.parents[b] < 0) continue;  // the root
        ShellBone bone;
        bone.name = sk.names[b];
        const assets::Mat3x4& w = b < sk.bind_world.size() ? sk.bind_world[b] : assets::Mat3x4{};
        bone.x = w.m[0][3];
        bone.y = w.m[1][3];
        bone.z = w.m[2][3];
        if (first_mesh[b] >= 0) {
            const ShellMesh& sm = info.meshes[static_cast<size_t>(first_mesh[b])];
            if (sm.max.x >= sm.min.x && sm.max.y >= sm.min.y) {
                // The mesh bounds are in the bone's frame; the placeholder shows (and takes clicks) in the model's, so the
                // rectangle goes through the bone's rotation (Thrawn's Revenge's GC menu turns its row bones 90 degrees:
                // a 200 x 30 row is 30 x 200 in the bone frame). Axis-aligned bones (every FoC shell) are unchanged.
                float lo_x = 0, lo_y = 0, hi_x = 0, hi_y = 0;
                for (int k = 0; k < 4; ++k) {
                    const float lx = (k & 1) ? sm.max.x : sm.min.x, ly = (k & 2) ? sm.max.y : sm.min.y;
                    const float wx = w.m[0][0] * lx + w.m[0][1] * ly, wy = w.m[1][0] * lx + w.m[1][1] * ly;
                    lo_x = k ? std::min(lo_x, wx) : wx;
                    hi_x = k ? std::max(hi_x, wx) : wx;
                    lo_y = k ? std::min(lo_y, wy) : wy;
                    hi_y = k ? std::max(hi_y, wy) : wy;
                }
                bone.half_size = {0.5f * (hi_x - lo_x), 0.5f * (hi_y - lo_y)};
                bone.rect_center = {0.5f * (hi_x + lo_x), 0.5f * (hi_y + lo_y)};
                bone.mesh = first_mesh[b];
            }
        }
        info.bones.push_back(std::move(bone));
    }
    return info;
}

std::vector<uint8_t> shell_mesh_hidden(const ShellModelInfo& info, int32_t alt) {
    std::vector<uint8_t> out(info.meshes.size(), 0);
    for (size_t m = 0; m < info.meshes.size(); ++m) {
        const ShellMesh& sm = info.meshes[m];
        out[m] = static_cast<uint8_t>(sm.hidden || (sm.alt >= 0 && sm.alt != alt));
    }
    return out;
}

// Retail 0x3e3a20 sets the terrain's Diffuse alpha directly. The shell draw multiplies
// by visibility instead, so start at full alpha even on TR boards authored at zero.
// Keep the model cache untouched and preserve the material's lighting channels.
static std::shared_ptr<const assets::ModelAsset> prepare_land_art(std::shared_ptr<const assets::ModelAsset> model) {
    std::shared_ptr<assets::ModelAsset> copy;
    for (size_t i = 0; i < model->submeshes.size(); ++i) {
        const auto& sub = model->submeshes[i];
        if (sub.mesh >= model->meshes.size()) continue;
        const auto& name = model->meshes[sub.mesh].name;
        if (!ascii_istarts_with(name, "land_art_ALT") || shell_alt_index(name) < 0) continue;
        const auto& params = sub.material.params;
        for (size_t j = 0; j < params.size(); ++j) {
            const auto& p = params[j];
            if (p.type != assets::ParamType::Float4 || !ascii_iequals(p.name, "Diffuse") || p.value.w == 1.0f) continue;
            if (!copy) copy = std::make_shared<assets::ModelAsset>(*model);
            copy->submeshes[i].material.params[j].value.w = 1.0f;
        }
    }
    return copy ? copy : model;
}

size_t ShellSet::load(const ComponentTable& table, const ModelLoader& loader, std::span<const std::string> names,
                      std::vector<std::string>* missing) {
    shells_.clear();
    if (!loader) return 0;
    for (uint32_t i = 0; i < table.size(); ++i) {
        const CommandBarComponent& c = table[i];
        if (c.type != ComponentType::Shell || c.model_name.empty()) continue;
        if (!names.empty()) {
            bool wanted = false;
            for (const std::string& n : names) wanted = wanted || table.find(n) == static_cast<int32_t>(i);
            if (!wanted) continue;
        }
        auto model = loader(c.model_name);
        if (!model) {
            if (missing) missing->push_back(c.model_name);
            continue;
        }
        Shell s;
        s.component = i;
        s.model_name = c.model_name;
        s.dialog_scene = data::parse_flag_char(c.raw_value("DIALOG_SCENE"));
        s.info = shell_model_info(*model);
        s.model = prepare_land_art(std::move(model));
        s.mesh_hidden = shell_mesh_hidden(s.info, s.alt);
        shells_.push_back(std::move(s));
    }
    return shells_.size();
}

void ShellSet::apply(HudLayout& layout) const {
    for (const Shell& s : shells_) {
        layout.set_shell_bones(s.component, s.info.bones);
        layout.set_shell_active(s.component, s.visible);
    }
}

namespace {
// The two instances' masks of a shell with a faded group (Shell::mask_main / mask_faded).
void shell_fade_masks(ShellSet::Shell& s) {
    s.mask_main.clear();
    s.mask_faded.clear();
    if (s.fade_alpha >= 1.0f || s.fade_prefix.empty()) return;
    s.mask_main = s.mesh_hidden;
    s.mask_faded.assign(s.mesh_hidden.size(), 1);
    for (size_t m = 0; m < s.info.meshes.size() && m < s.mesh_hidden.size(); ++m) {
        const std::string& n = s.info.meshes[m].name;
        if (n.size() < s.fade_prefix.size() ||
            !ascii_iequals(std::string_view(n).substr(0, s.fade_prefix.size()), s.fade_prefix))
            continue;
        s.mask_main[m] = 1;
        s.mask_faded[m] = s.mesh_hidden[m];
    }
}
}  // namespace

void ShellSet::set_alt(uint32_t component, int32_t alt) {
    for (Shell& s : shells_)
        if (s.component == component && s.alt != alt) {
            s.alt = alt;
            s.mesh_hidden = shell_mesh_hidden(s.info, alt);
            shell_fade_masks(s);
        }
}

void ShellSet::set_mesh_alpha(uint32_t component, std::string_view prefix, float alpha) {
    for (Shell& s : shells_)
        if (s.component == component && (s.fade_alpha != alpha || s.fade_prefix != prefix)) {
            s.fade_prefix = std::string(prefix);
            s.fade_alpha = alpha;
            shell_fade_masks(s);
        }
}

void ShellSet::set_visible(uint32_t component, bool visible) {
    for (Shell& s : shells_)
        if (s.component == component) s.visible = visible;
}

const ShellSet::Shell* ShellSet::find(uint32_t component) const {
    for (const Shell& s : shells_)
        if (s.component == component) return &s;
    return nullptr;
}

namespace {
struct P3 {
    float x, y, z;
};
P3 vertex_at(const assets::Submesh& sm, uint32_t i, const assets::Mat3x4* to_model) {
    float v[3];
    std::memcpy(v, sm.vertices.data() + static_cast<size_t>(i) * assets::vertex_stride(sm.layout), sizeof v);  // position first
    if (!to_model) return {v[0], v[1], v[2]};
    const auto& m = to_model->m;
    return {m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2] + m[0][3], m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2] + m[1][3],
            m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2] + m[2][3]};
}
uint32_t index_at(const assets::Submesh& sm, uint32_t k) {
    if (sm.index_type == assets::IndexType::U16) {
        uint16_t i = 0;
        std::memcpy(&i, sm.indices.data() + static_cast<size_t>(k) * 2u, 2u);
        return i;
    }
    uint32_t i = 0;
    std::memcpy(&i, sm.indices.data() + static_cast<size_t>(k) * 4u, 4u);
    return i;
}
// The z of triangle (a, b, c) at (x, y) when the point is inside its x / y projection (edges included).
bool triangle_z(P3 a, P3 b, P3 c, float x, float y, float& z) {
    const float d = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
    if (d == 0.0f) return false;
    const float l0 = ((b.y - c.y) * (x - c.x) + (c.x - b.x) * (y - c.y)) / d;
    const float l1 = ((c.y - a.y) * (x - c.x) + (a.x - c.x) * (y - c.y)) / d;
    const float l2 = 1.0f - l0 - l1;
    if (l0 < 0.0f || l1 < 0.0f || l2 < 0.0f) return false;
    z = l0 * a.z + l1 * b.z + l2 * c.z;
    return true;
}
}  // namespace

int32_t shell_mesh_at(const ShellSet::Shell& shell, Vec2f p) {
    if (!shell.model) return -1;
    const assets::ModelAsset& md = *shell.model;
    int32_t best = -1;
    float best_z = 0.0f;
    for (size_t m = 0; m < md.meshes.size(); ++m) {
        const assets::MeshInfo& mi = md.meshes[m];
        if (!mi.collision_enabled) continue;
        const int32_t alt = shell_alt_index(mi.name);
        if (alt >= 0 && alt != shell.alt) continue;
        for (uint32_t s = mi.first_submesh; s < mi.first_submesh + mi.submesh_count && s < md.submeshes.size(); ++s) {
            const assets::Submesh& sm = md.submeshes[s];
            const assets::Mat3x4* to_model =
                !sm.skinned() && sm.attach_bone < md.skeleton.bind_world.size() ? &md.skeleton.bind_world[sm.attach_bone] : nullptr;
            const uint32_t stride = assets::vertex_stride(sm.layout);
            const uint32_t isz = assets::index_size(sm.index_type);
            if (sm.vertices.size() < static_cast<size_t>(sm.vertex_count) * stride || sm.indices.size() < static_cast<size_t>(sm.index_count) * isz)
                continue;
            for (uint32_t k = 0; k + 2 < sm.index_count; k += 3) {
                const uint32_t i0 = index_at(sm, k), i1 = index_at(sm, k + 1), i2 = index_at(sm, k + 2);
                if (i0 >= sm.vertex_count || i1 >= sm.vertex_count || i2 >= sm.vertex_count) continue;
                float z = 0.0f;
                if (!triangle_z(vertex_at(sm, i0, to_model), vertex_at(sm, i1, to_model), vertex_at(sm, i2, to_model), p.x, p.y, z)) continue;
                if (best < 0 || z > best_z) {
                    best = static_cast<int32_t>(m);
                    best_z = z;
                }
            }
        }
    }
    return best;
}

bool shells_block_world(const ShellSet& shells, const HudLayout& layout, const ComponentTable& table, Vec2f p) {
    for (const ShellSet::Shell& s : shells.shells()) {
        if (!s.visible || !layout.shell_active(s.component) || !s.model) continue;
        const Vec2f off = layout.shell_offset(s.component);
        const int32_t m = shell_mesh_at(s, {p.x - off.x, p.y - off.y});
        if (m < 0) continue;
        const int32_t c = table.find(s.model->meshes[static_cast<size_t>(m)].name);
        return c < 0 || !table[static_cast<size_t>(c)].no_hidden_collision;
    }
    return false;
}

}  // namespace alamo::ui
