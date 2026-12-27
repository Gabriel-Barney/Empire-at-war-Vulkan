#include "game_ui.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string_view>
#include <utility>

#include "alamo/assets/texture.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/data/values.hpp"
#include "alamo/game/host_text.hpp"
#ifdef ALAMO_PARTICLES_HAVE_SIM
#include "alamo/render/particles/particle_still.hpp"
#endif
#include "alamo/vfs/vfs.hpp"

#include <windows.h>

namespace alamo::game {

namespace {

// mcx2 t07 (docs/MODS.md "Asset salvage and GUI fallback"): reads a path from a chosen copy (Vfs::read_nth), so a mod's GUI file that fails
// to load can be replaced by the next layer's copy (usually the base game's). Without a Vfs it is the plain provider.
class LayerFallbackFiles final : public FileProvider {
public:
    LayerFallbackFiles(const FileProvider& files, const vfs::Vfs* v) : files_(files), vfs_(v) {}
    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        const size_t n = copy_of(path);
        return n == 0 || !vfs_ ? files_.read(path, out) : vfs_->read_nth(path, n, out);
    }
    bool exists(std::string_view path) const override {
        std::vector<uint8_t> b;
        return copy_of(path) == 0 ? files_.exists(path) : read(path, b);
    }
    std::string origin(std::string_view path) const override { return files_.origin(path); }
    // Moves `path` on to its next copy; false (nothing changed) when there is none. *where = the copy's location.
    bool next(std::string_view path, std::string* where) {
        if (!vfs_) return false;
        std::vector<uint8_t> b;
        vfs::Vfs::Resolution r{};
        const size_t n = copy_of(path) + 1;
        if (!vfs_->read_nth(path, n, b, &r)) return false;
        copies_[ascii_upper(path)] = n;
        if (where) *where = r.location;
        return true;
    }

private:
    size_t copy_of(std::string_view path) const {
        const auto it = copies_.find(ascii_upper(path));
        return it == copies_.end() ? 0 : it->second;
    }
    const FileProvider& files_;
    const vfs::Vfs* vfs_;
    std::map<std::string, size_t> copies_;
};

void report_gui_fallback(const char* path, const std::string& why, const std::string& where) {
    std::fprintf(stderr, "gui_fallback: %s did not load (%s); using the next layer's copy %s\n", path, why.c_str(),
                 where.c_str());
}

}  // namespace

bool GameUi::debug_hud_hit(bool tactical, int32_t mouse_x, int32_t mouse_y) {
    if (!hud_hit_debug_) return false;
    const bool fixed = hud_hit_px_ >= 0;
    const int32_t px = fixed ? hud_hit_px_ : mouse_x, py = fixed ? hud_hit_py_ : mouse_y;
    const int32_t component = tactical ? tactical_hud.hit_test(px, py) : galactic_hud.hit_test(px, py);
    if (component == hud_hit_last_) return false;
    hud_hit_last_ = component;
    const auto index = static_cast<size_t>(component);
    const char* name = index < components.size() ? components[index].name.c_str() : "-";
    std::printf("hud hit (%s): %d %s at %d,%d\n", tactical ? "tactical" : "galactic", component, name, px, py);
    return fixed;
}

bool GameUi::init(GpuCore& gpu, const GameData& data, ui::MenuProviders providers, std::string* err) {
    std::string e;
    // A mod's GUIDialogs.rc / .xml, MT_CommandBar.mtd / .tga that does not load falls back to the next layer's copy with
    // a gui_fallback line, instead of the game refusing to start. [port] retail's behaviour for a broken
    // copy is not checked; the game cannot run without them, so a fallback is never worse.
    LayerFallbackFiles gui_files(*data.files, data.vfs);
    for (uint32_t failed = 0; !ui::load_gui_data(gui_files, gui_data, &e, &failed);) {
        bool moved = false;
        for (const auto& [path, bit] : {std::pair{ui::kGuiDialogsRcPath, ui::kGuiRcFailed},
                                        std::pair{ui::kGuiDialogsXmlPath, ui::kGuiXmlFailed}}) {
            std::string where;
            if ((failed & bit) && gui_files.next(path, &where)) {
                report_gui_fallback(path, e, where);
                moved = true;
            }
        }
        if (!moved) {
            if (err) *err = "GUI dialogs: " + e;
            return false;
        }
        gui_data = ui::GuiData{};
    }
    if (!gui_data.script.merge(ui::kPortDialogsRc, &e)) std::fprintf(stderr, "port dialogs: %s\n", e.c_str());  // camera / controls
    if (!gui_data.script.extend(ui::kPortDialogExtensionsRc, &e)) std::fprintf(stderr, "port dialog controls: %s\n", e.c_str());  // v-sync mode
    std::vector<uint8_t> mtd;
    constexpr const char* kMtd = "Data\\Art\\Textures\\MT_CommandBar.mtd";
    while (true) {
        if (!gui_files.read(kMtd, mtd)) e = "missing or unreadable";
        else if (atlas.parse(mtd, &e)) break;
        std::string where;
        if (!gui_files.next(kMtd, &where)) {
            if (err) *err = std::string("MT_CommandBar.mtd: ") + e;
            return false;
        }
        report_gui_fallback(kMtd, e, where);
        atlas = ui::TextureAtlas{};
    }
    std::shared_ptr<const assets::TextureAsset> atlas_tex = gpu.cache->texture("MT_CommandBar.tga");
    std::optional<vfs::Vfs::Resolution> atlas_source;
    if (data.vfs && atlas_tex && !atlas_tex->is_fallback) atlas_source = data.vfs->resolve(atlas_tex->name);
    if ((!atlas_tex || atlas_tex->is_fallback) && data.vfs) {
        // The copy the cache found did not decode: every copy of each lookup candidate, in lookup order (the cache stops
        // at the first candidate that exists, so a later candidate's first copy, e.g. the base game's .dds behind a
        // mod's broken .tga, was never tried; the copy that failed fails again and is passed over).
        for (const auto& c : assets::texture_lookup("MT_CommandBar.tga")) {
            std::vector<uint8_t> bytes;
            vfs::Vfs::Resolution where{};
            bool done = false;
            for (size_t n = 0; !done && data.vfs->read_nth(c.path, n, bytes, &where); ++n) {
                auto t = std::make_shared<assets::TextureAsset>();
                std::string why;
                if (assets::decode_texture(std::move(bytes), *t, &why)) {
                    report_gui_fallback(c.path.c_str(), "did not decode", where.location);
                    atlas_tex = std::move(t);
                    atlas_source = where;
                    done = true;
                }
            }
            if (done) break;
        }
    }
    if (!atlas_tex || atlas_tex->is_fallback || !gpu.hud.set_atlas_texture(*atlas_tex)) {
        if (err) *err = "MT_CommandBar.tga not loaded";
        return false;
    }
    atlas.texture_width = atlas_tex->width;
    atlas.texture_height = atlas_tex->height;
    const vfs::Layer* layer = data.vfs && atlas_source ? data.vfs->layer_of(*atlas_source) : nullptr;
    atlas.base_command_bar = layer && !layer->from_mod();
    {
        // Retail's text language: the Windows user language through its table, else English (legacy docs/re/UI.md 3.5);
        // a missing MasterTextFile_<LANGUAGE>.DAT falls back to English, a DAT with a bad record keeps the entries
        // before it (text_salvaged).
        const std::string language = ui::retail_language_for_langid(GetUserDefaultLangID());
        std::string log;
        if (!ui::load_master_text(*data.files, language, text, &log))
            std::fprintf(stderr, "MasterTextFile not loaded: keys shown as text\n");
        if (!log.empty()) std::fprintf(stderr, "%s", log.c_str());
        std::printf("text: %s, %zu strings\n", text.language.c_str(), text.size());
    }
    // [port] dev tool, off by default: ALAMO_PSEUDO_LOC=1 makes every MasterTextFile string 35 % longer (overflow check)
    if (env_or_empty("ALAMO_PSEUDO_LOC") == "1") {
        text.pseudo_localize_all();
        std::printf("pseudo-localization on: %zu strings\n", text.size());
    }
    story_text = text.snapshot();
    // The game's own fonts (EmpireAtWar-Bold ...) live inside StarWarsG.exe: register them as private fonts before the
    // rasterizer is made (mod dirs first, then the FoC root, then EaW's GameData; earlier roots win per name).
    {
        std::vector<std::string> font_roots = data.vfs ? vfs::mod_layer_roots(*data.vfs) : std::vector<std::string>{};
        font_roots.push_back(data.root);
        if (data.vfs && !data.vfs->eaw_root().empty()) font_roots.push_back(data.vfs->eaw_root());
        const std::vector<ui::GameFont> fonts_found = ui::register_game_fonts(font_roots);
        std::printf("fonts: %zu game fonts registered\n", fonts_found.size());
    }
    raster = ui::make_system_rasterizer();
    fonts = std::make_unique<ui::FontCache>(*raster);
    gui.init(gui_data.script, gui_data.skin, atlas, *fonts, &text);
    gui.set_image_resolver([this](std::string_view t) { return pages.resolve(t); });
    providers.hotkeys = &hotkeys;
    providers.bindings = &bindings;
    front.init(gui, ui::build_campaign_menu(data.db), std::move(providers));

    // HUD tables and shells.
    if (!components.load(*data.files, &e)) std::fprintf(stderr, "CommandBarComponents: %s\n", e.c_str());
    const render::TextureSource tex = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
    auto loader = [&gpu](std::string_view n) { return gpu.cache->model(n); };
    {
        // HUD_GAPS §4.2: map_shell (planetary_mode.alo) = the advanced planet map; its day_clock bone hosts the first day pip.
        // GALACTIC_DIALOGS §1.2: the battle-prompt shells (top-centre banners), shown by GalacticHud::shell_visibility().
        std::vector<std::string> names = {"i_main_commandbar", "i_main_organize", "map_shell", "pending_battle_shell",
                                          "story_pending_battle_shell", "pause_shell"};
        // A mod's own Dialog_Scene shells (Thrawn's Revenge: the Galactic Conquest menu, s_shield_24 and its submenus)
        // stay hidden until a Lua GUI_Component_Visibility shows them (GalacticHud::build). FoC's own Dialog_Scene shells
        // belong to the panels (game_main.cpp, HudPanel::shell_names) and map_overlay_shell to the planet map.
        for (uint32_t i = 0; i < components.size(); ++i) {
            const ui::CommandBarComponent& c = components[i];
            if (c.type != ui::ComponentType::Shell || c.model_name.empty() || !data::parse_flag_char(c.raw_value("DIALOG_SCENE")))
                continue;
            static constexpr std::string_view kOwned[] = {"market_frame", "bm_frame", "corruption_shell", "hack_shell",
                                                          "good_hero_frame", "evil_hero_frame", "map_overlay_shell"};
            if (std::none_of(std::begin(kOwned), std::end(kOwned), [&](std::string_view o) { return ascii_iequals(o, c.name); }))
                names.push_back(c.name);
        }
        std::vector<std::string> missing;
        galactic_shells.load(components, loader, names, &missing);
        for (const std::string& m : missing) std::fprintf(stderr, "galactic HUD: shell %s missing\n", m.c_str());
        galactic_shells_ok = !galactic_shells.empty() && galactic_drawer.upload(gpu.renderer, galactic_shells, tex, &e);
    }
    {
        // #1037: pause_shell (i_attack_mode.alo), shown by TacticalHud::pause_shell_shown() while the game is paused.
        // #1485: i_main_reinforce (i_main_reinforce.alo), shown by TacticalHud::reinforce_shell_shown() while the list is open.
        const std::string names[] = {"i_main_skirmish", "pause_shell", "i_main_reinforce"};
        std::vector<std::string> missing;
        tactical_shells.load(components, loader, names, &missing);
        for (const std::string& m : missing) std::fprintf(stderr, "tactical HUD: shell %s missing\n", m.c_str());
        tactical_shells_ok = !tactical_shells.empty() && tactical_drawer.upload(gpu.renderer, tactical_shells, tex, &e);
    }
    radar_drawer.set_loader(loader, tex);  // models are uploaded the first time a ping names them (prepare)
    radar_models_ok = true;
    story_arrow_drawer.set_loader(loader, tex, data.files.get());
    galactic_drawer.wait_uploads(gpu.up);
    tactical_drawer.wait_uploads(gpu.up);
    // The command bar is always shown; the fleet organiser only with a selected planet ([port]: no planet selection yet),
    // map_shell only while the advanced planet map is open (the host's build_galactic_hud).
    for (const ui::ShellSet::Shell& s : galactic_shells.shells())
        galactic_shells.set_visible(s.component, s.model_name.find("organize") == std::string::npos &&
                                                     static_cast<size_t>(s.component) < components.size() &&
                                                     components[s.component].name != "i_main_organize" &&
                                                     components[s.component].name != "map_shell" &&
                                                     components[s.component].name != "pending_battle_shell" &&
                                                     components[s.component].name != "story_pending_battle_shell" &&
                                                     components[s.component].name != "pause_shell" &&
                                                     !data::parse_flag_char(components[s.component].raw_value("DIALOG_SCENE")));
    for (const ui::ShellSet::Shell& s : tactical_shells.shells())
        tactical_shells.set_visible(s.component, static_cast<size_t>(s.component) < components.size() &&
                                                     components[s.component].name != "pause_shell" &&
                                                     components[s.component].name != "i_main_reinforce");
    galactic_hud.init(components, atlas, *fonts, &text);
    tactical_hud.init(components, atlas, *fonts, &text);
    tactical_config.load(data.db.constants());
    if (const char* dbg = std::getenv("ALAMO_HUD_HIT_DEBUG")) {
        hud_hit_debug_ = dbg[0] != '\0' && dbg[0] != '0';
        int x = -1, y = -1;
        if (std::strchr(dbg, ',') && std::sscanf(dbg, "%d,%d", &x, &y) == 2) {
            hud_hit_px_ = x;
            hud_hit_py_ = y;
        }
    }
    galactic_shells.apply(galactic_hud.layout());
    tactical_shells.apply(tactical_hud.layout());
    hud_types = ui::build_hud_type_table(data.types);
    // UI sounds: the GUI / HUD SFX hooks are installed by the host (audio).
    return true;
}

void GameUi::set_faction(std::string_view faction, std::string_view good_side, std::string_view evil_side) {
    const bool good = !good_side.empty() && ascii_iequals(faction, good_side), evil = !evil_side.empty() && ascii_iequals(faction, evil_side);
    const int32_t shell_alt = good ? 1 : evil ? 0 : 2;
    faction_alt_ = good ? 0 : 1;
    for (const ui::ShellSet::Shell& s : galactic_shells.shells()) galactic_shells.set_alt(s.component, shell_alt);
    for (const ui::ShellSet::Shell& s : tactical_shells.shells()) {
        // #1485: i_main_reinforce's ALT0..4 selects row count, not faction.
        if (static_cast<size_t>(s.component) < components.size() && components[s.component].name == "i_main_reinforce") continue;
        tactical_shells.set_alt(s.component, shell_alt);
    }
}

void GameUi::resize(uint32_t w, uint32_t h, int32_t ui_scale_pct) {
    const float s = static_cast<float>(ui_scale_pct) / 100.0f;
    gui.set_ui_scale(s);
    galactic_hud.set_ui_scale(s);
    tactical_hud.set_ui_scale(s);
    gui.resize(w, h);
    galactic_hud.resize(w, h);
    tactical_hud.resize(w, h);
    galactic_shells.apply(galactic_hud.layout());
    tactical_shells.apply(tactical_hud.layout());
    galactic_hud.layout().update(galactic_hud.canvas(), components);
    tactical_hud.layout().update(tactical_hud.canvas(), components);
}

std::vector<ui::HudQuad> GameUi::hero_glow([[maybe_unused]] const FileProvider& files, [[maybe_unused]] double seconds) {
    std::vector<ui::HudQuad> out;
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (!hero_glow_) {
        hero_glow_ = render::particles::ParticleLibrary(&files).get("p_hero_empire_fx.alo");  // [name-ok: the engine's one glow, for every faction]
        if (!hero_glow_) hero_glow_ = std::make_shared<render::particles::SystemDef>();
    }
    for (const render::particles::StillParticle& p : render::particles::still_particles(*hero_glow_, seconds)) {
        const ui::GuiImage image = pages.resolve(p.emitter->color_texture);
        if (!image.valid) continue;  // asked for now, there on a later frame
        ui::HudQuad& q = out.emplace_back();
        q.min = {-0.5f * p.size, -0.5f * p.size};
        q.max = {0.5f * p.size, 0.5f * p.size};
        q.uv0 = {p.u0, p.v0};
        q.uv1 = {p.u1, p.v1};
        q.page = image.page;
        const auto byte = [](float v) { return static_cast<uint8_t>(std::lround(v * 255.0f)); };
        q.color = {byte(p.color[0]), byte(p.color[1]), byte(p.color[2]), byte(p.color[3])};
    }
#endif
    return out;
}

void GameUi::upload_pages(GpuCore& gpu, render::PlanetPortraits* portraits, double budget_ms) {
    const auto t0 = budget_ms > 0.0 ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    uint32_t disk_loaded = 0;
    for (ui::GuiImagePages::Entry& e : pages.entries()) {
        if (e.width != 0 || e.failed) continue;
        if (render::is_planet_portrait_name(e.name)) {  // rendered planet model (pending for a few frames)
            const auto t = portraits ? portraits->texture(e.name) : nullptr;
            if (!t) {
                if (!portraits || portraits->failed(e.name)) pages.set_failed(e.page);
                continue;
            }
            if (gpu.hud.set_image_page(e.page, *t)) pages.set_loaded(e.page, t->width, t->height);
            else pages.set_failed(e.page);
            continue;
        }
        if (const auto m = memory_textures.find(e.name); m != memory_textures.end()) {
            if (gpu.hud.set_image_page(e.page, *m->second)) pages.set_loaded(e.page, m->second->width, m->second->height);
            else pages.set_failed(e.page);
            continue;
        }
        if (budget_ms > 0.0 && disk_loaded > 0) {
            const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (elapsed >= budget_ms) break;
        }
        const auto tex = gpu.cache->texture(e.name);
        ++disk_loaded;
        if (!tex || tex->is_fallback || !gpu.hud.set_image_page(e.page, *tex)) pages.set_failed(e.page);
        else pages.set_loaded(e.page, tex->width, tex->height);
    }
}

void GameUi::shutdown(GpuCore& gpu) {
    story_text.reset();
    galactic_drawer.destroy(gpu.renderer);
    tactical_drawer.destroy(gpu.renderer);
    radar_drawer.destroy(gpu.renderer);
    story_arrow_drawer.destroy(gpu.renderer);
    panel_drawer.destroy(gpu.renderer);
}

}  // namespace alamo::game
