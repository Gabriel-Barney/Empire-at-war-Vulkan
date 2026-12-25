#include "alamo/ui/hud_shell_draw.hpp"

#include "alamo/rhi/upload.hpp"
#include "alamo/ui/hud_renderer.hpp"

namespace alamo::ui {

render::Lighting ShellDrawer::hud_lighting() {
    // Retail's HUD scenes (0x30ae50: 0xfb8 / 0xfc8 / 0xfd8, each a new RtsSceneClass 0x272100) keep the scene
    // constructor's default environment; nothing sets their lights afterwards. 0x272100 writes env +0x60 sun specular
    // (1,1,1), +0x6c ambient 0, +0x78.. intensities (0.5, 1, 1), +0x84 sun colour (1,1,1), +0x90 / +0x9c fill colours
    // (0.25, 0.25, 0.5), and 0x276d80 the directions (sun yaw 0 / elevation 45 deg, fills yaw 120 / 210, elevation
    // -10 deg); 0x277830 turns them into the light set (fills without specular). A lit HUD material (Thrawn's Revenge's
    // Rebel_Faceplate_ALT1: Diffuse 1, Specular 1, Emissive 0, MeshAlpha's mul_x2) reads about 0.35 irradiance here.
    render::Lighting l = render::Lighting::engine_default();
    l.sun.direction = render::light_direction(0.0f, 0.7853982f);
    l.sun.color = {1.0f, 1.0f, 1.0f};
    l.sun.specular = {1.0f, 1.0f, 1.0f};
    l.sun.intensity = 0.5f;
    const float fill_yaw[2] = {2.0943951f, 3.6651914f};
    for (int i = 0; i < 2; ++i) {
        render::DirLight& f = l.fill[i];
        f.direction = render::light_direction(fill_yaw[i], -0.1745329f);
        f.color = {0.25f, 0.25f, 0.5f};
        f.specular = {0.0f, 0.0f, 0.0f};
        f.intensity = 1.0f;
    }
    l.ambient = {0.0f, 0.0f, 0.0f};
    l.fog_enabled = false;
    l.space = true;
    l.environment = "hud";
    return l;
}

bool ShellDrawer::upload(render::Renderer& r, const ShellSet& set, const render::TextureSource& textures, std::string* error) {
    destroy(r);
    bool ok = true;
    for (const ShellSet::Shell& s : set.shells()) {
        Entry e;
        e.component = s.component;
        e.model = std::make_unique<render::GpuModel>();
        std::string err;
        if (!r.upload_model(s.model, textures, *e.model, nullptr, &err)) {
            ok = false;
            if (error) *error += s.model_name + ": " + err + "; ";
            r.destroy_model(*e.model);  // what did upload may still be copying
            continue;
        }
        models_.push_back(std::move(e));
    }
    return ok;
}

void ShellDrawer::make_resident(render::Renderer& r) {
    for (Entry& e : models_) r.make_resident(*e.model);
}

bool ShellDrawer::resident() const {
    for (const Entry& e : models_)
        if (!e.model->resident()) return false;
    return true;
}

void ShellDrawer::wait_uploads(rhi::Uploader& up) const {
    for (const Entry& e : models_) {
        for (const rhi::UploadTicket& t : e.model->buffer_tickets)
            if (t) up.wait(t);
        for (const render::GpuTexture& t : e.model->textures)
            if (t.ticket) up.wait(t.ticket);
    }
}

void ShellDrawer::instances(const ShellSet& set, const HudLayout& layout, std::vector<render::Instance>& out, int32_t half) const {
    for (const Entry& e : models_) {
        const ShellSet::Shell* s = set.find(e.component);
        if (!s || !s->visible) continue;
        if (half >= 0 && s->dialog_scene != (half == 2)) continue;
        const Vec2f off = layout.shell_offset(e.component);
        render::Instance in;
        in.model = e.model.get();
        in.transform.m[0][3] = off.x;
        in.transform.m[1][3] = off.y;
        in.mesh_hidden = s->mesh_hidden;
        // The renderer's R4 alternate test (GpuSubmesh::alt != Instance::alt -> skipped) runs on top of mesh_hidden:
        // with the default Instance::alt 0 every _ALT1 / _ALT2 mesh (Rebel / Underworld faceplate and help droid,
        // reinforcement_window_ALT<n>) was dropped even though the faction mask showed it (playtest: no galactic
        // faceplate, trade routes through the radar box). The shell's faction alternate is the instance's.
        in.alt = static_cast<int>(s->alt);
        if (s->mask_main.empty()) {
            out.push_back(in);
            continue;
        }
        // #1070 the faded group (retail 0x3e3a20 sets those meshes' Diffuse alpha): a second instance of the same
        // model with only those meshes, at the group's alpha.
        in.mesh_hidden = s->mask_main;
        out.push_back(in);
        in.mesh_hidden = s->mask_faded;
        in.light_scale.w = s->fade_alpha;
        out.push_back(in);
    }
}

bool ShellDrawer::draw(render::Renderer& r, rhi::Frame& frame, VkCommandBuffer cmd, const HudCanvas& canvas,
                       const ShellSet& set, const HudLayout& layout, uint32_t half, render::DrawStats* stats) {
    if (half != 0 && half != 2) return true;
    make_resident(r);  // after this frame's record_acquires (the HUD pass is recorded after the world)
    scratch_.clear();
    instances(set, layout, scratch_, static_cast<int32_t>(half));
    if (scratch_.empty()) return true;
    const render::Lighting world = r.lighting();
    r.set_lighting(hud_lighting());
    const bool ok = r.draw(frame, cmd, hud_ortho_view(canvas, kHudCameraShells), scratch_, render::DrawMode::Lit, stats);
    r.set_lighting(world);
    return ok;
}

void ShellDrawer::destroy(render::Renderer& r) {
    for (Entry& e : models_) r.destroy_model(*e.model);
    models_.clear();
}

}  // namespace alamo::ui
