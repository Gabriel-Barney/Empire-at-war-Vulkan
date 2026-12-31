// alamo_ui_hud tests (P2, CPU only; no framework, non-zero exit on failure): HUD canvas + ortho cameras at
// 1024x768 / 1920x1080 / 1280x1024 / 800x600, font pixel rule, CommandBarComponents parsing, MTD atlas and
// MasterTextFile DAT readers (+ English fallback), shell-bone layout with Hor+ anchoring, radial wipe geometry,
// draw-list batching and frame order, text layout, projection of brackets / bars / control-group numbers
// (constant size, off-screen, size classes), selection circles, input routing and the selection panel.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/log.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/hud_abilities.hpp"
#include "alamo/ui/hud_canvas.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/ui/hud_world.hpp"
#include "alamo/ui/input.hpp"
#include "alamo/ui/picking.hpp"
#include "alamo/ui/tactical_hud.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "hud_test_data.hpp"
#ifdef ALAMO_UI_HAVE_VFS
#include "alamo/vfs/vfs.hpp"
#endif

using namespace alamo;
using namespace alamo::ui;

using ::alamo::test::g_fail;

namespace {

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

class MemProvider final : public FileProvider {
public:
    void put(std::string path, std::vector<uint8_t> bytes) { files_[normalize_path(path)] = std::move(bytes); }
    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        const auto it = files_.find(normalize_path(path));
        if (it == files_.end()) return false;
        out = it->second;
        return true;
    }
    bool exists(std::string_view path) const override { return files_.count(normalize_path(path)) != 0; }
    std::string origin(std::string_view path) const override { return exists(path) ? "mem" : ""; }

private:
    std::map<std::string, std::vector<uint8_t>> files_;
};

void put32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

std::vector<uint8_t> make_mtd(const std::vector<AtlasEntry>& es) {
    std::vector<uint8_t> b;
    put32(b, static_cast<uint32_t>(es.size()));
    for (const AtlasEntry& e : es) {
        char name[64] = {};
        std::memcpy(name, e.name.data(), std::min<size_t>(63, e.name.size()));
        b.insert(b.end(), name, name + 64);
        put32(b, e.x);
        put32(b, e.y);
        put32(b, e.width);
        put32(b, e.height);
        b.push_back(e.alpha ? 1 : 0);
    }
    return b;
}

std::vector<uint8_t> make_dat(const std::vector<std::pair<std::string, std::u16string>>& kv) {
    std::vector<uint8_t> b;
    put32(b, static_cast<uint32_t>(kv.size()));
    for (const auto& [k, v] : kv) {
        put32(b, crc32(k.data(), k.size()));
        put32(b, static_cast<uint32_t>(v.size()));
        put32(b, static_cast<uint32_t>(k.size()));
    }
    for (const auto& kvp : kv)
        for (char16_t c : kvp.second) {
            b.push_back(static_cast<uint8_t>(c & 0xFF));
            b.push_back(static_cast<uint8_t>(c >> 8));
        }
    for (const auto& kvp : kv) b.insert(b.end(), kvp.first.begin(), kvp.first.end());
    return b;
}

// Camera straight above the origin looking down (-Z), north = up on screen.
View top_view(uint32_t w, uint32_t h, float height = 1000.0f) {
    CameraParams p;
    p.eye = {0, -0.001f, height};
    p.target = {0, 0, 0};
    p.fov_x = 0.9599311f;
    p.znear = 10.0f;
    p.zfar = 7000.0f;
    return make_view(p, w, h);
}

// ---------------------------------------------------------------------------------------------- tests
void test_canvas() {
    const HudCanvas a = HudCanvas::make(1024, 768);
    CHECK(near(a.width, 1024) && near(a.height, 768) && near(a.units_per_pixel_x, 1) && near(a.scale_x, 1));
    const HudCanvas b = HudCanvas::make(1920, 1080);
    CHECK(near(b.width, 1920.0f * 768.0f / 1080.0f) && near(b.height, 768) && near(b.scale_x, b.width / 1024.0f) &&
          near(b.scale_y, 1.0f) && near(b.units_per_pixel_x, b.width / 1920.0f) && near(b.units_per_pixel_y, 768.0f / 1080.0f));
    const HudCanvas c = HudCanvas::make(1280, 1024);
    CHECK(near(c.width, 1024) && near(c.height, 1024.0f * 1024.0f / 1280.0f) && near(c.scale_y, c.height / 768.0f));
    const HudCanvas d = HudCanvas::make(800, 600);
    CHECK(near(d.width, 1024) && near(d.height, 768) && near(d.units_per_pixel_x, 1.28f) && d.text_wrap_factor() == 0.95f);
    CHECK(a.text_wrap_factor() == 1.0f);
    CHECK(a.font_height() == 768 && b.font_height() == 1080 && c.font_height() == 1024);  // no UI scale: the screen height
    // [port: Gabriel] DPI-style UI scale: 100 % is the original's size on a 1440p screen (1440 / 768 pixels per unit), so at
    // 3840 x 2160 the canvas is 1152 units high (text sized for 1440); 125 % gives 921.6 units (text for 1800); 150 % is exactly
    // the fitted canvas; larger scales keep the fitted canvas (the original size).
    const HudCanvas e = HudCanvas::make(3840, 2160, 1.0f), f = HudCanvas::make(3840, 2160, 1.25f), g = HudCanvas::make(3840, 2160, 3.0f);
    CHECK(near(e.width, 3840.0f / kUiScaleUnitPixels, 1e-2f) && near(e.height, 1152) && near(e.units_per_pixel_y, 1152.0f / 2160.0f) &&
          e.font_height() == 1440);
    CHECK(near(f.width, 3840.0f / 1.25f / kUiScaleUnitPixels, 1e-2f) && near(f.height, 921.6f, 1e-2f) && f.font_height() == 1800);
    const HudCanvas fit = HudCanvas::make(3840, 2160), uhd15 = HudCanvas::make(3840, 2160, 1.5f);
    CHECK(uhd15.width == fit.width && uhd15.height == fit.height && uhd15.font_height() == 2160);
    // Past the original size only the text grows: 175 % = 7 / 6 of the original's text, 200 % and up 4 / 3 (the cap).
    const HudCanvas uhd175 = HudCanvas::make(3840, 2160, 1.75f), uhd2 = HudCanvas::make(3840, 2160, 2.0f);
    CHECK(uhd175.width == fit.width && uhd175.height == fit.height && uhd175.font_height() == 2520);
    CHECK(uhd2.width == fit.width && uhd2.height == fit.height && uhd2.font_height() == 2880);
    CHECK(g.width == fit.width && g.height == fit.height && g.font_height() == 2880 && g.ui_scale == 3.0f);
    // 1080p and 1440p at 100 % are the original fitted size and text; 1080p at 125 % has 1.25 x the text, at 150 % 4 / 3.
    const HudCanvas hd = HudCanvas::make(1920, 1080, 1.0f), qhd = HudCanvas::make(2560, 1440, 1.0f);
    CHECK(hd.width == b.width && hd.height == b.height && hd.font_height() == 1080);
    const HudCanvas hd125 = HudCanvas::make(1920, 1080, 1.25f), hd15 = HudCanvas::make(1920, 1080, 1.5f);
    CHECK(hd125.height == b.height && hd125.font_height() == 1350 && hd15.height == b.height && hd15.font_height() == 1440);
    CHECK(near(qhd.height, 768) && qhd.font_height() == 1440);
    const HudCanvas h = HudCanvas::make(1024, 768, 1.0f);  // the base size: 100 % is the original
    CHECK(h.width == a.width && h.height == a.height && h.font_height() == 768);
    for (const HudCanvas* cv : {&a, &b, &c, &d, &e, &f}) {
        // Corners and round trips.
        const Vec2f tl = cv->pixel_to_canvas(0, 0), br = cv->pixel_to_canvas(static_cast<float>(cv->screen_width),
                                                                             static_cast<float>(cv->screen_height));
        CHECK(near(tl.x, -0.5f * cv->width) && near(tl.y, 0.5f * cv->height) && near(br.x, 0.5f * cv->width) &&
              near(br.y, -0.5f * cv->height));
        CHECK(near(cv->corners[0].x, tl.x) && near(cv->corners[2].y, br.y));
        const Vec2f ftl = cv->fraction_to_canvas(0.0f, 0.0f), fctr = cv->fraction_to_canvas(0.5f, 0.5f),
                    fbr = cv->fraction_to_canvas(1.0f, 1.0f), fwin = cv->fraction_to_canvas(0.5f, 0.4f),
                    fcdn = cv->fraction_to_canvas(0.005f, 0.10f);
        CHECK(near(ftl.x, tl.x) && near(ftl.y, tl.y) && near(fctr.x, 0.0f) && near(fctr.y, 0.0f) &&
              near(fbr.x, br.x) && near(fbr.y, br.y));
        CHECK(near(fwin.x, 0.0f) && near(fwin.y, 0.1f * cv->height));
        CHECK(near(fcdn.x, -0.495f * cv->width) && near(fcdn.y, 0.4f * cv->height));
        const Vec2f p = cv->canvas_to_pixel(123.0f, -45.0f), q = cv->pixel_to_canvas(p.x, p.y);
        CHECK(near(q.x, 123.0f, 1e-2f) && near(q.y, -45.0f, 1e-2f));
        // Three ortho cameras spanning the canvas; near/far per legacy docs/re/UI.md 2.4.
        CHECK(near(cv->cameras[kHudCameraComponents].half_width, 0.5f * cv->width) &&
              near(cv->cameras[kHudCameraShells].half_height, 0.5f * cv->height));
        CHECK(cv->cameras[0].znear == 0.1f && cv->cameras[0].zfar == 40.0f && cv->cameras[1].znear == 0.01f &&
              cv->cameras[1].zfar == 500.0f && cv->cameras[2].zfar == 40.0f);
        const auto m = cv->cameras[kHudCameraShells].view_proj();
        const float z = cv->cameras[1].eye_z() - cv->cameras[1].znear;
        const float x = 0.5f * cv->width, y = 0.5f * cv->height;
        CHECK(near(m[0][0] * x + m[0][3], 1.0f) && near(m[1][1] * y + m[1][3], 1.0f) && near(m[2][2] * z + m[2][3], 0.0f, 1e-5f));
        const float zf = cv->cameras[1].eye_z() - cv->cameras[1].zfar;
        CHECK(near(m[2][2] * zf + m[2][3], 1.0f, 1e-5f));
        // Snapping lands on whole pixels.
        const Vec2f s = cv->snap_to_pixel({10.3f, 7.7f});
        const Vec2f sp = cv->canvas_to_pixel(s.x, s.y);
        CHECK(near(sp.x, std::round(sp.x), 1e-3f) && near(sp.y, std::round(sp.y), 1e-3f));
    }
    // Font pixel rule: point * (screenH * 96 / 600) / 72.
    CHECK(near(font_pixel_height(9, 768), 15.36f) && font_pixel_height_int(9, 768) == 15);
    CHECK(near(font_pixel_height(9, 1080), 21.6f) && font_pixel_height_int(9, 1080) == 21);
    CHECK(near(font_pixel_height(9, 1024), 20.48f) && font_pixel_height_int(9, 1024) == 20);
    CHECK(font_pixel_height_int(8, 1440) == 25);  // fractions dropped, 25.6 is not rounded up (0x2706c0 [H], #2254)
    CHECK(font_pixel_height_int(7, 600) == 9 && font_pixel_height_int(0.01f, 100) == 1);
}

void test_components() {
    if (alamo::test::run_synthetic_part()) {
        const ComponentTable t = hud_test::load_table();
        CHECK(t.size() == 16);  // duplicate st_health replaced in place
        const CommandBarComponent* b = t.get("ST_BRACKET_SMALL");
        CHECK(b && b->type == ComponentType::TextButton && b->no_shell && b->has_color && b->color == (Rgba8{0, 255, 0, 255}));
        CHECK(b && b->icon_alternate_texture.size() == 2 && b->icon_alternate_texture[1] == "i_icon_select_small_r.tga");
        const CommandBarComponent* h = t.get("st_health");
        CHECK(h && t.find("st_health") == 4 && h->bar_overlay.size() == 2 && h->smooth_bar && h->max_bar_level == 10);
        const CommandBarComponent* s = t.get("i_main_skirmish");
        CHECK(s && s->type == ComponentType::Shell && s->model_name == "i_tactical_controls.alo" && s->hidden &&
              s->model_offset_x && s->model_offset_y);
        const CommandBarComponent* g = t.get("st_control_group");
        CHECK(g && g->font_point_size == 9.0f && near(g->text_offset.y, -32) && g->text_outline && g->has_text_color);
        const CommandBarComponent* r = t.get("radar");
        CHECK(r && r->has_size && near(r->size.x, 171) && near(r->size.y, 175));
        const CommandBarComponent* tb = t.get("tooltip_back");  // tag-named form
        CHECK(tb && tb->base_layer == 10);
        const CommandBarComponent* ss = t.get("s_select_00");
        CHECK(ss && ss->tooltip_text.size() == 2 && ss->blank_texture.size() == 2 && ss->raw_value("group") == "Tactical_Selection");
        CHECK(t.find("missing") == -1);
    }

    // Real data: ALAMO_FOC_DATA with Data\XML\CommandBarComponent*.xml.
    if (!alamo::test::run_retail_part()) return;
    if (const char* root = std::getenv("ALAMO_FOC_DATA")) {
        std::string err;
#ifdef ALAMO_UI_HAVE_VFS
        vfs::VfsConfig cfg;  // the XML lives in config.meg in a retail install
        cfg.foc_root = root;
        auto vfs_files = vfs::Vfs::create(cfg, &err);
        if (!vfs_files) return;
        const FileProvider& files = *vfs_files;
#else
        DirectoryProvider files(root);
#endif
        ComponentTable real;
        if (real.load(files, &err)) {
            uint32_t counts[6] = {};
            for (const CommandBarComponent& c : real.items()) ++counts[static_cast<size_t>(c.type)];
            std::printf("real CommandBarComponents: %zu components (Shell %u, Button %u, TextButton %u, Bar %u, Icon %u)\n",
                        real.size(), counts[1], counts[2], counts[3], counts[4], counts[5]);
            CHECK(real.size() >= 800 && counts[1] >= 18 && counts[4] >= 80);
            CHECK(real.get("st_bracket_large") && real.get("generic_flytext") && real.get("s_select_23"));  // 00..23 in FoC
            // P2 data check (2026-10-29, legacy docs/re/UI.md §1.4 / §6): what the shipped files settle.
            // (1) Layer identity: Base_Layer spans exactly 0..10 and the tooltips (drawn on HUD layer 10) carry 10.
            int32_t max_layer = -1;
            for (const CommandBarComponent& c : real.items()) max_layer = std::max(max_layer, c.base_layer);
            CHECK(max_layer == 10);
            for (const char* n : {"tooltip_back", "tooltip_name", "tooltip_icon"}) {
                const CommandBarComponent* c = real.get(n);
                CHECK(c && c->base_layer == 10);
            }
            for (const char* n : {"st_bracket_small", "st_health", "st_shields_large", "st_power", "st_control_group"}) {
                const CommandBarComponent* c = real.get(n);
                CHECK(c && c->base_layer == 0);
            }
            CHECK(real.get("generic_flytext") && real.get("generic_flytext")->base_layer == 1);
            // (2) Bar geometry comes from the atlas: frame and every fill level share one size per class (34 / 68 / 102 x 2
            // canvas units); GameConstants Health_Bar_Scale and friends have no reader (STRATEGIC_GAPS §7.2).
            // (3) The bracket art (i_icon_select_*) is in no atlas: vanilla has nothing to draw for st_bracket_*.
            TextureAtlas real_atlas;
            std::vector<uint8_t> mtd;
            if (files.read("Data\\Art\\Textures\\MT_CommandBar.mtd", mtd) && real_atlas.parse(mtd, &err)) {
                const struct {
                    const char* comp;
                    uint32_t width;
                } bars[] = {{"st_health", 34}, {"st_health_medium", 68}, {"st_health_large", 102},
                            {"st_shields", 34}, {"st_shields_medium", 68}, {"st_shields_large", 102}};
                for (const auto& bar : bars) {
                    const CommandBarComponent* c = real.get(bar.comp);
                    CHECK(c && c->bar_texture.size() == 11 && c->bar_overlay.size() == 11 && c->max_bar_level == 10 && c->smooth_bar);
                    if (!c || c->bar_texture.empty() || c->bar_overlay.empty()) continue;
                    CHECK(near(c->scale, 1.0f));
                    for (const std::string& tex : c->bar_texture) {
                        const AtlasEntry* e = real_atlas.find(tex);
                        CHECK(e && e->width == bar.width && e->height == 2);
                    }
                    for (const std::string& tex : c->bar_overlay) {
                        const AtlasEntry* e = real_atlas.find(tex);
                        CHECK(e && e->width == bar.width && e->height == 2);
                    }
                }
                for (const char* n : {"st_bracket_small", "st_bracket_medium", "st_bracket_large"}) {
                    const CommandBarComponent* c = real.get(n);
                    CHECK(c && c->icon_alternate_texture.size() == 2);
                    if (!c) continue;
                    for (const std::string& tex : c->icon_alternate_texture) CHECK(real_atlas.find(tex) == nullptr);
                }
#ifdef ALAMO_UI_HAVE_ABILITIES
                // QA D5: every ability type's button icon exists (a missing one leaves the lavender blank of special_button_NN).
                for (uint32_t ty = 1; ty <= 75; ++ty) {
                    const std::string icon = ability_icon(static_cast<uint8_t>(ty));
                    if (!icon.empty() && !real_atlas.find(icon)) std::printf("ability %u: %s not in the atlas\n", ty, icon.c_str());
                    CHECK(icon.empty() || real_atlas.find(icon));
                }
#endif
            } else {
                std::printf("real data: MT_CommandBar.mtd: %s\n", err.c_str());
            }
        } else {
            std::printf("real data: %s\n", err.c_str());
        }
    }
}

void test_atlas_text() {
    std::vector<AtlasEntry> es = {{"i_bar_control_wide", 1, 2, 3, 4, true}, {"I_Radar_Map_Grid.TGA", 10, 20, 30, 40, false}};
    TextureAtlas a;
    CHECK(a.parse(make_mtd(es)));
    CHECK(a.size() == 2);
    const AtlasEntry* e = a.find("I_BAR_CONTROL_WIDE.tga");
    CHECK(e && e->x == 1 && e->height == 4 && e->alpha);
    e = a.find("Data\\Art\\Textures\\i_radar_map_grid.dds");
    CHECK(e && e->width == 30 && !e->alpha);
    // #727 Alternate_Icon_Prefix (0x352d80 [H]): the prefixed texture when the atlas has it, else the plain one.
    // ledger: verifies Faction.Alternate_Icon_Prefix
    {
        TextureAtlas p;
        p.add({"i_foo.tga", 1, 0, 8, 8, true});
        p.add({"R_I_FOO.tga", 2, 0, 8, 8, true});
        p.add({"i_bar.tga", 3, 0, 8, 8, true});
        p.set_alternate_prefix(" r_ ");
        CHECK(p.find("i_foo.tga") && p.find("i_foo.tga")->x == 2 && p.find("I_BAR")->x == 3);
        p.set_alternate_prefix("e_");
        CHECK(p.find("i_foo")->x == 1);
        p.set_alternate_prefix("");
        CHECK(p.find("i_foo")->x == 1);
    }
    std::vector<uint8_t> trunc = make_mtd(es);
    trunc.resize(trunc.size() - 1);
    TextureAtlas b;
    CHECK(!b.parse(trunc) && b.size() == 0);

    const std::vector<std::pair<std::string, std::u16string>> kv = {{"TEXT_BUTTON_BEGIN", u"Begin"},
                                                                   {"TEXT_TOOLTIP_GALACTIC_RESERVE", u"Credits \u00e9"}};
    TextDatabase d;
    CHECK(d.parse(make_dat(kv)) && d.size() == 2);
    CHECK(d.find("TEXT_BUTTON_BEGIN") && *d.find("TEXT_BUTTON_BEGIN") == u"Begin");
    // q6 t14 (GALACTIC_DIALOGS §2.7): case-sensitive CRC-32 lookup; a missing id shows as itself and is remembered (the
    // runtime-addition map; find() keeps reporting the file's table only); [MISSING] for an add = 0 lookup, a null key or a
    // table that never loaded.
    CHECK(!d.find("text_button_begin") && !d.find("TEXT_NOPE"));
    CHECK(d.text("text_button_begin") == u"text_button_begin" && d.text("TEXT_BUTTON_BEGIN") == u"Begin");
    CHECK(d.added() == 1 && d.text("TEXT_NOPE") == u"TEXT_NOPE" && d.added() == 2 && d.text("TEXT_NOPE") == u"TEXT_NOPE" && d.added() == 2);
    CHECK(d.text("TEXT_OTHER", false) == u"[MISSING]" && d.added() == 2 && d.text("TEXT_NOPE", false) == u"TEXT_NOPE");
    CHECK(d.text(std::string_view()) == u"[MISSING]" && d.text("x\xc3\xa9") == u"xé");  // UTF-8 -> UTF-16
    CHECK(TextDatabase{}.text("TEXT_BUTTON_BEGIN") == u"[MISSING]" && !TextDatabase{}.loaded() && d.loaded());
    TextDatabase esc;  // "\n" stays two characters in the table (the wrapped-text splitter breaks the line)
    esc.add("TEXT_ESC", u"a\\nb");
    CHECK(*esc.find("TEXT_ESC") == u"a\\nb" && esc.text("TEXT_ESC") == u"a\\nb");
    std::vector<uint8_t> bad = make_dat(kv);
    bad.resize(bad.size() - 3);  // the last key cut: the entries before it are kept (text_salvaged)
    TextDatabase e2;
    std::string why;
    CHECK(e2.parse(bad, &why) && e2.size() == kv.size() - 1 && e2.salvaged() && e2.declared() == kv.size() &&
          why.find("text_salvaged") != std::string::npos);
    {  // one bad value count in the middle: the keys come from the file's tail, entries before the bad record are kept
        const std::vector<std::pair<std::string, std::u16string>> three = {{"TEXT_A", u"aa"}, {"TEXT_B", u"bb"}, {"TEXT_C", u"cc"}};
        std::vector<uint8_t> one_bad = make_dat(three);
        one_bad[4 + 12 + 4] = 200;  // record 1 claims 200 characters
        TextDatabase s;
        CHECK(s.parse(one_bad) && s.size() == 1 && s.text("TEXT_A") == u"aa" && s.salvaged());
        std::vector<uint8_t> none = make_dat(three);
        none[4 + 4] = 200;  // record 0 bad: nothing to keep
        CHECK(!s.parse(none) && s.size() == 0);
        TextDatabase ok;
        CHECK(ok.parse(make_dat(three)) && !ok.salvaged() && ok.size() == 3);
    }
    // Retail's language from the Windows LANGID (legacy docs/re/MCX2_T02_ASSET_SALVAGE.md 5)
    CHECK(retail_language_for_langid(0x0407) == "GERMAN" && retail_language_for_langid(0x0807) == "GERMAN");
    CHECK(retail_language_for_langid(0x040C) == "FRENCH" && retail_language_for_langid(0x2C0A) == "SPANISH");
    CHECK(retail_language_for_langid(0x0419) == "RUSSIAN" && retail_language_for_langid(0x0415) == "POLISH");
    CHECK(retail_language_for_langid(0x0411) == "ENGLISH" && retail_language_for_langid(0x0804) == "ENGLISH");
    CHECK(retail_language_for_langid(0x041E) == "ENGLISH" && retail_language_for_langid(0x0413) == "ENGLISH");
    CHECK(retail_language_for_langid(0x0809) == "ENGLISH" && retail_language_for_langid(0x0816) == "ENGLISH");
    // Language fallback to English.
    MemProvider files;
    files.put("Data\\Text\\MasterTextFile_ENGLISH.DAT", make_dat(kv));
    TextDatabase g;
    std::string log;
    CHECK(load_master_text(files, "german", g, &log) && g.language == "ENGLISH" && log.find("GERMAN") != std::string::npos);
    files.put("Data\\Text\\MasterTextFile_GERMAN.DAT", make_dat({{"TEXT_BUTTON_BEGIN", u"Beginnen"}}));
    TextDatabase g2;
    CHECK(load_master_text(files, "German", g2) && g2.language == "GERMAN" && g2.text("TEXT_BUTTON_BEGIN") == u"Beginnen");
    // #45 t08 text_or_port: the table's (German) entry; a key the table lacks shows the English stand-in, pseudo-localized
    // with the table; no table: the English as written.
    CHECK(text_or_port(&g2, "TEXT_BUTTON_BEGIN", U"Begin") == U"Beginnen" && text_or_port(&g2, "TEXT_NOPE", U"Begin") == U"Begin");
    CHECK(text_or_port(nullptr, "TEXT_BUTTON_BEGIN", U"Begin") == U"Begin");
    g2.pseudo_localize_all();
    CHECK(text_or_port(&g2, "TEXT_NOPE", U"Begin") == utf16_to_utf32(pseudo_localize(u"Begin")));
    CHECK(text_or_port(&g2, nullptr, U"Begin") == utf16_to_utf32(pseudo_localize(u"Begin")));  // no retail key: a port string
    CHECK(utf16_to_utf32(u"a\U0001F600") == U"a\U0001F600" && utf8_to_utf32("x\xc3\xa9") == U"x\u00e9");
}

// [port] pseudo-localization (ALAMO_PSEUDO_LOC, off unless asked for).
void test_pseudo_localize() {
    // 18 units -> 6 more (brackets + 4 doubled letters, spread over the letters); the space stays, so the text can wrap.
    const std::u16string c = pseudo_localize(u"Corellian Corvette");
    CHECK(c.size() == 24 && c.front() == u'[' && c.back() == u']');
    CHECK(c.find(u' ') != std::u16string::npos && c.find(u'\u00c7') == 1);
    CHECK(pseudo_localize(u"Corellian Corvette") == c);
    // 30-40 % from 10 units on, whatever the mix of letters and other characters.
    for (size_t n = 10; n < 400; ++n) {
        std::u16string s;
        for (size_t i = 0; i < n; ++i) s.push_back(i % 5 == 4 ? u' ' : (i % 7 == 3 ? u'7' : u'x'));
        const size_t out = pseudo_localize(s).size();
        CHECK(out * 10 >= n * 13 && out * 10 <= n * 14);
    }
    CHECK(pseudo_localize(u"OK").size() == 4);  // short strings: at least the brackets
    // Inserts and escapes survive unchanged and in order; "%" followed by text is no spec.
    const std::u16string f = pseudo_localize(u"Salvage: $ %d of %.0f%% by %ls\\n##1 at ##2 %+d");
    for (std::u16string_view t : {u"%d", u"%.0f", u"%%", u"%ls", u"\\n", u"##1", u"##2", u"%+d"}) CHECK(f.find(t) != std::u16string::npos);
    CHECK(f.find(u"%d") < f.find(u"%.0f") && f.find(u"##1") < f.find(u"##2"));
    const std::u16string p = pseudo_localize(u"reduced by 50% due to ash");
    CHECK(p.find(u"% d") != std::u16string::npos && p.find(u"due") == std::u16string::npos);
    // Nothing to accent: as written (empty, blanks, numbers, a bare insert).
    for (std::u16string_view t : {u"", u"   ", u"0", u"____", u"%d", u"##1"}) CHECK(pseudo_localize(t) == t);
    // The whole table, seen through the lookups; a missing key still shows the key.
    TextDatabase d;
    d.add("TEXT_A", u"Good against");
    d.pseudo_localize_all();
    CHECK(d.find("TEXT_A") && *d.find("TEXT_A") == pseudo_localize(u"Good against") && d.text("TEXT_NOPE") == u"TEXT_NOPE");
    // t47: strings the port adds follow the table.
    TextDatabase plain;
    CHECK(plain.port_text(U"V-Sync Mode") == U"V-Sync Mode");
    CHECK(d.port_text(U"V-Sync Mode") == utf16_to_utf32(pseudo_localize(u"V-Sync Mode")) && d.port_text(U"60") == U"60");
    CHECK(fit_width_scale(100.0f, 110.0f) == 1.0f && fit_width_scale(100.0f, 75.0f) == 0.75f && fit_width_scale(100.0f, 10.0f) == 0.5f);
}

void test_layout() {
    const ComponentTable t = hud_test::load_table();
    const auto shell = static_cast<uint32_t>(t.find("i_main_skirmish"));
    HudLayout l;
    // Shell model space (stage 2, verified on i_tactical_controls.alo): origin = the anchored corner, bones extend
    // right / up (radar at (102, 98)) -> origin on the bottom-left canvas corner at every resolution.
    l.set_shell_bones(shell, {{"radar", 102, 98, 0}, {"s_select_00", 380, 93, 4}, {"st_health", 0, 0, 0}});
    for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}, std::pair{1280u, 1024u}}) {
        const HudCanvas cv = HudCanvas::make(w, h);
        l.update(cv, t);
        const Vec2f off = l.shell_offset(shell);
        CHECK(near(off.x, -0.5f * cv.width) && near(off.y, -0.5f * cv.height));
        const ComponentPlacement& r = l.placement(static_cast<uint32_t>(t.find("radar")));
        CHECK(r.placed && r.from_bone && r.shell == static_cast<int32_t>(shell) && near(r.center.x, 102 + off.x) &&
              near(r.center.y, 98 + off.y));
        // No_Shell components never take a bone.
        CHECK(!l.placement(static_cast<uint32_t>(t.find("st_health"))).placed);
        // The radar keeps its distance to the left / bottom canvas edge at every resolution.
        CHECK(near(r.center.x - (-0.5f * cv.width), 102.0f, 1e-2f) && near(r.center.y - (-0.5f * cv.height), 98.0f, 1e-2f));
        CHECK(near(l.placement(static_cast<uint32_t>(t.find("s_select_00"))).z, 4.0f));
    }
    // Bones extending left / down (mean < -1) anchor to the right / top edge; an inactive shell places nothing.
    l.set_shell_bones(shell, {{"radar", -102, -98, 0}});
    l.update(HudCanvas::make(1920, 1080), t);
    CHECK(near(l.shell_offset(shell).x, 0.5f * HudCanvas::make(1920, 1080).width) && near(l.shell_offset(shell).y, 384.0f));
    l.set_shell_active(shell, false);
    l.update(HudCanvas::make(1920, 1080), t);
    CHECK(!l.placement(static_cast<uint32_t>(t.find("radar"))).placed && !l.shell_active(shell) && l.shells().size() == 1);
    // Fallback positions when no bone exists.
    HudLayout f;
    const HudCanvas cv = HudCanvas::make(1920, 1080);
    apply_tactical_fallback_layout(t, cv, f);
    f.update(cv, t);
    const ComponentPlacement& p = f.placement(static_cast<uint32_t>(t.find("s_select_00")));
    CHECK(p.placed && !p.from_bone);
    CHECK(f.placement(static_cast<uint32_t>(t.find("radar"))).placed);
}

void test_draw_list() {
    HudQuad q;
    q.min = {0, 0};
    q.max = {10, 10};
    HudVertex v[11];
    const float fills[] = {0.0f, 5.0f, 12.5f, 13.0f, 25.0f, 50.0f, 99.0f, 100.0f};
    const uint32_t want[] = {0, 3, 3, 4, 4, 6, 10, 4};
    for (size_t i = 0; i < 8; ++i) CHECK(radial_wipe(q, fills[i], v) == want[i]);
    // 50 %: fan centre, bottom-centre start, corners/midpoints, ends at top-centre (the last half of the clock).
    CHECK(radial_wipe(q, 50.0f, v) == 6 && near(v[0].x, 5) && near(v[0].y, 5) && near(v[1].x, 5) && near(v[1].y, 0) &&
          near(v[2].x, 0) && near(v[2].y, 0) && near(v[5].x, 5) && near(v[5].y, 10));
    // 25 %: from 9 o'clock (left-centre) over the top-left corner to 12 o'clock.
    CHECK(radial_wipe(q, 25.0f, v) == 4 && near(v[1].x, 0) && near(v[1].y, 5) && near(v[2].x, 0) && near(v[2].y, 10) &&
          near(v[3].x, 5) && near(v[3].y, 10));
    // Batching by page, order kept; the list gives the effect (STRATEGIC_GAPS §7.2).
    HudDrawList dl;
    HudQuad a = q, b = q, c = q;
    b.page = kHudPageAtlas;
    c.page = kHudPageAtlas;
    dl.add(3, HudList::Opaque, a);
    dl.add(3, HudList::Opaque, b);
    dl.add(3, HudList::Opaque, b);
    dl.add(3, HudList::Additive, c);
    HudQuad d = q;
    d.fill = 25.0f;
    dl.add(3, HudList::Alpha, d);
    dl.add(99, HudList::Text, a);  // clamped to layer 12
    CHECK(dl.total() == 6 && dl.items(12, HudList::Text).size() == 1);
    std::vector<HudVertex> vs;
    std::vector<uint32_t> is;
    std::vector<HudDrawList::Batch> bs;
    dl.build_geometry(3, HudList::Opaque, vs, is, bs);
    CHECK(vs.size() == 12 && is.size() == 18 && bs.size() == 2 && bs[1].index_count == 12 && bs[0].effect == HudEffect::PrimOpaque);
    dl.build_geometry(3, HudList::Additive, vs, is, bs);
    CHECK(bs.size() == 3 && bs[2].effect == HudEffect::PrimAdditive && bs[2].page == kHudPageAtlas);  // same page, new effect
    dl.build_geometry(3, HudList::Alpha, vs, is, bs);
    CHECK(vs.size() == 16 + 4 && is.size() == 24 + 6 && bs.back().effect == HudEffect::PrimAlpha);  // 25 %: 4 vertices
    // QA D2: a layer never merges into the previous layer's batch (a draw step such as the shell models may run between them).
    {
        HudDrawList ld;
        HudQuad lq = q;
        lq.page = kHudPageAtlas;
        ld.add(1, HudList::Alpha, lq);
        ld.add(1, HudList::Alpha, lq);
        ld.add(2, HudList::Alpha, lq);
        ld.add(2, HudList::Text, lq);  // same effect and page: merges inside its own layer
        ld.add(3, HudList::Alpha, lq);
        std::vector<HudVertex> lv;
        std::vector<uint32_t> li;
        std::vector<HudDrawList::Batch> lb;
        HudDrawList::LayerBatchRanges lr{};
        ld.build_layers(lv, li, lb, &lr);
        CHECK(lb.size() == 3 && lb[0].index_count == 12 && lb[1].index_count == 12 && lb[2].index_count == 6);
        CHECK(lr[0].first == lr[0].second && lr[1].first == 0 && lr[1].second == 1 && lr[2].first == 1 && lr[2].second == 2 &&
              lr[3].first == 2 && lr[3].second == 3);
        ld.build_layers(lv, li, lb);  // a second list (dialogs, cursor) never joins the first one's last batch
        CHECK(lb.size() == 6);
    }
    // The selector table (0..13) and the list -> effect map.
    CHECK(hud_list_effect(HudList::Quads) == HudEffect::PrimOpaque && hud_list_effect(HudList::Dial) == HudEffect::PrimAlpha &&
          hud_list_effect(HudList::DialAlt) == HudEffect::PrimAdditive && hud_list_effect(HudList::Extra) == HudEffect::PrimModulate &&
          hud_list_effect(HudList::Text) == HudEffect::PrimAlpha && hud_list_effect(HudList::ModelText) == HudEffect::PrimAlpha);
    CHECK(std::string_view(hud_effect_name(HudEffect::PrimOpaque)) == "Engine\\PrimOpaque" &&
          std::string_view(hud_effect_name(HudEffect::PrimAlpha)) == "Engine\\PrimAlpha" &&
          std::string_view(hud_effect_name(HudEffect::PrimAlphaScanlines)) == "Engine\\PrimAlphaScanlines" &&
          std::string_view(hud_effect_name(static_cast<HudEffect>(kHudEffectCount))).empty());
    // Movie quads: alpha movies on PrimAlpha (straight alpha), others PrimOpaque (STRATEGIC_GAPS §7.3).
    HudDrawList mv;
    {  // #725 CB_Movie_Offset: the advisor movie's top-left at bone + CB_Movie_Offset + Commandbar_Offset
        // ledger: verifies GameConstants.CB_Movie_Offset
        const Vec2f off = advisor_movie_offset("5 100");
        CHECK(off.x == 5.0f && off.y == 100.0f);
        const Vec2f dflt = advisor_movie_offset("");
        CHECK(dflt.x == 0.0f && dflt.y == 200.0f);
        Vec2f mn, mx;
        advisor_movie_rect({10, 20}, {0, 200}, {200, 200}, mn, mx);  // FoC: the bone is the bottom-left corner
        CHECK(mn.x == 10.0f && mn.y == 20.0f && mx.x == 210.0f && mx.y == 220.0f);
        advisor_movie_rect({10, 20}, {5, 100}, {200, 50}, mn, mx);
        CHECK(mn.x == 15.0f && mn.y == 70.0f && mx.x == 215.0f && mx.y == 120.0f);
    }
    add_movie_quad(mv, 0, {0, 0}, {200, 200}, 20, true);
    add_movie_quad(mv, 0, {0, 0}, {800, 600}, 21, false);
    CHECK(mv.items(0, HudList::Alpha).size() == 1 && mv.items(0, HudList::Opaque).size() == 1 &&
          mv.items(0, HudList::Alpha)[0].page == 20 && mv.items(0, HudList::Opaque)[0].color == (Rgba8{255, 255, 255, 255}));
    {  // topmost_hit: highest layer; same shell + depth -> first mesh (Thrawn's Revenge's row over its state marker).
        const HudCanvas cv = HudCanvas::make(1024, 768);
        const Vec2f at = cv.pixel_to_canvas(512.5f, 384.5f);
        HudHitBox row = make_hit_box(4, 7, at, {200, 30}), marker = make_hit_box(36, 8, at, {200, 30});
        CHECK(topmost_hit(std::vector<HudHitBox>{row, marker}, cv, 512, 384) == 36);  // no shell info: the layer
        row.shell = marker.shell = 9;
        row.z = marker.z = 7.0f;
        row.mesh = 4;
        marker.mesh = 36;
        CHECK(topmost_hit(std::vector<HudHitBox>{row, marker}, cv, 512, 384) == 4);
        CHECK(topmost_hit(std::vector<HudHitBox>{marker, row}, cv, 512, 384) == 4);
        marker.z = 8.0f;  // the marker's bone is nearer the viewer: it wins
        CHECK(topmost_hit(std::vector<HudHitBox>{row, marker}, cv, 512, 384) == 36);
        // TR's GC menu: faction_02 (layer 7, bone z 9.49) over its layer-8 overlay disabled_faction_02 (bone z 2.52).
        row.z = 9.4911f;
        marker.z = 2.5152f;
        CHECK(topmost_hit(std::vector<HudHitBox>{row, marker}, cv, 512, 384) == 4);
        CHECK(topmost_hit(std::vector<HudHitBox>{marker, row}, cv, 512, 384) == 4);
        marker.shell = 10;  // another shell: the layer again
        CHECK(topmost_hit(std::vector<HudHitBox>{row, marker}, cv, 512, 384) == 36);
    }
    // Frame order: every layer exactly once, ascending, shells / dialogs / cursor in between.
    int next = 0;
    size_t shells = 0;
    for (const HudFrameStep& s : hud_frame_steps()) {
        if (s.kind == HudStepKind::Layers) {
            CHECK(s.first == next);
            next = s.last + 1;
        }
        if (s.kind == HudStepKind::ShellModels) ++shells;
    }
    CHECK(next == 13 && shells == 3 && hud_frame_steps().back().kind == HudStepKind::Cursor);
    CHECK(hud_frame_steps()[1].kind == HudStepKind::ShellModels && hud_frame_steps()[11].kind == HudStepKind::Dialogs);
    // Dialog_Scene shells (half 2) right after layers 5-6 (and Models2), before layers 7-8 (retail 0x67440 [H]).
    for (size_t i = 0; i < hud_frame_steps().size(); ++i)
        if (hud_frame_steps()[i].kind == HudStepKind::ShellModels && hud_frame_steps()[i].first == 2)
            CHECK(hud_frame_steps()[i + 1].kind == HudStepKind::Layers && hud_frame_steps()[i + 1].first == 7);
}

// #1468: a command-bar component's font (Text / Button) is requested bold, as retail's 0x349a20 / 0x34a4b0 / 0x351d50
// ask the font manager for bold = 1; the tooltip and in-world fonts keep the face's own weight.
void test_component_font_bold() {
    struct Recorder final : GlyphRasterizer {
        std::unique_ptr<GlyphRasterizer> box = make_box_rasterizer();
        std::vector<FontRequest> asked;
        int32_t create_font(const FontRequest& req, FontMetrics& out) override {
            asked.push_back(req);
            return box->create_font(req, out);
        }
        bool rasterize(int32_t font, char32_t c, GlyphBitmap& out) override { return box->rasterize(font, c, out); }
        const char* name() const override { return "recorder"; }
    } rec;
    FontCache fonts(rec, 128);
    const int32_t text = fonts.component_font("Arial", 8.0f, FontUse::Text, 1080);
    CHECK(!rec.asked.empty() && rec.asked.back().face == "Arial" && rec.asked.back().bold);
    const int32_t button = fonts.component_font({}, 0.0f, FontUse::Button, 1080);
    CHECK(rec.asked.back().bold);
    fonts.component_font({}, 0.0f, FontUse::Tooltip, 1080);
    CHECK(rec.asked.back().face == "Arial" && !rec.asked.back().bold);
    // the plain lookup keeps the face's weight, and is a different cache entry from the bold one
    const int32_t plain = fonts.font("Arial", 8.0f, 1080);
    CHECK(!rec.asked.back().bold && plain != text && text >= 0 && button >= 0);
    CHECK(fonts.font("Arial", 8.0f, 1080, 1.0f, true) == text);
}

void test_text() {
    auto box = make_box_rasterizer();
    FontCache fonts(*box, 128);
    const HudCanvas cv = HudCanvas::make(1920, 1080);
    const int32_t f = fonts.font("EmpireAtWar-Medium", 9, cv.screen_height);
    CHECK(f >= 0 && fonts.metrics(f).pixel_height == 21 && fonts.font("empireatwar-medium", 9, 1080) == f);
    CHECK(fonts.font("EmpireAtWar-Medium", 9, 768) != f);
    CHECK(face_is_bold("EmpireAtWar-Bold") && !face_is_bold("Arial"));
    HudDrawList dl;
    HudTextStyle st;
    st.font = f;
    st.align = TextAlign::Center;
    const float w = add_text(dl, 1, HudList::Text, fonts, cv, U"12 3", {0, 0}, st);
    // 4 advances of round(22 * 0.6) = 13 px -> 52 px; 3 visible glyphs.
    CHECK(near(w, 52.0f * cv.units_per_pixel_x) && dl.items(1, HudList::Text).size() == 3);
    const HudQuad& g0 = dl.items(1, HudList::Text)[0];
    const Vec2f px = cv.canvas_to_pixel(g0.min.x, g0.max.y);
    CHECK(near(px.x, std::round(px.x), 1e-2f) && near(px.y, std::round(px.y), 1e-2f));  // snapped
    CHECK(g0.page >= kHudPageFontBase && g0.uv1.x > g0.uv0.x);
    // Outline adds four copies, emboss one.
    HudDrawList dl2;
    st.outline = st.emboss = true;
    add_text(dl2, 0, HudList::Text, fonts, cv, U"7", {0, 0}, st);
    CHECK(dl2.items(0, HudList::Text).size() == 6);
    CHECK(fonts.page_count() == 1 && fonts.measure(f, U"") == 0);
    // The system rasteriser opens a face (GDI on Windows; substituted when EmpireAtWar is not installed).
    auto sys = make_system_rasterizer();
    FontCache sf(*sys);
    const int32_t sfid = sf.font("EmpireAtWar-Medium", 9, 768);
    CHECK(sfid >= 0);
    if (sfid >= 0) {
        CHECK(sf.metrics(sfid).pixel_height == 15 && sf.measure(sfid, U"88") > 0);
        std::printf("system rasteriser %s: face '%s', %d px, ascent %d\n", sys->name(), sf.metrics(sfid).actual_face.c_str(),
                    sf.metrics(sfid).pixel_height, sf.metrics(sfid).ascent);
    }
}

// ---- game fonts (find_truetype_fonts / register_game_fonts) ----

void put_be16(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    v[at] = static_cast<uint8_t>(x >> 8);
    v[at + 1] = static_cast<uint8_t>(x);
}
void put_be32(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    put_be16(v, at, x >> 16);
    put_be16(v, at + 2, x & 0xFFFFu);
}

// Minimal sfnt: cmap / glyf / head / loca / name (family + full name, Windows Unicode English).
std::vector<uint8_t> make_test_sfnt(const std::u16string& family, const std::u16string& full) {
    std::vector<uint8_t> name(6 + 24);
    put_be16(name, 2, 2);
    put_be16(name, 4, 30);
    const std::u16string* strs[2] = {&family, &full};
    const uint32_t ids[2] = {1, 4};
    uint32_t off = 0;
    for (int i = 0; i < 2; ++i) {
        const size_t r = 6 + static_cast<size_t>(i) * 12;
        put_be16(name, r, 3);
        put_be16(name, r + 2, 1);
        put_be16(name, r + 4, 0x409);
        put_be16(name, r + 6, ids[i]);
        put_be16(name, r + 8, static_cast<uint32_t>(strs[i]->size() * 2));
        put_be16(name, r + 10, off);
        off += static_cast<uint32_t>(strs[i]->size() * 2);
    }
    for (int i = 0; i < 2; ++i)
        for (char16_t c : *strs[i]) {
            name.push_back(static_cast<uint8_t>(c >> 8));
            name.push_back(static_cast<uint8_t>(c));
        }
    std::vector<uint8_t> head(54, 0);
    put_be32(head, 12, 0x5F0F3CF5u);
    const char* tags[5] = {"cmap", "glyf", "head", "loca", "name"};
    const std::vector<uint8_t> four(4, 0);
    const std::vector<uint8_t>* data[5] = {&four, &four, &head, &four, &name};
    std::vector<uint8_t> f(12 + 5 * 16, 0);
    put_be32(f, 0, 0x00010000u);
    put_be16(f, 4, 5);
    put_be16(f, 6, 64);
    put_be16(f, 8, 2);
    put_be16(f, 10, 5 * 16 - 64);
    for (int i = 0; i < 5; ++i) {
        const size_t r = 12 + static_cast<size_t>(i) * 16;
        std::memcpy(f.data() + r, tags[i], 4);
        put_be32(f, r + 8, static_cast<uint32_t>(f.size()));
        put_be32(f, r + 12, static_cast<uint32_t>(data[i]->size()));
        f.insert(f.end(), data[i]->begin(), data[i]->end());
        while (f.size() % 4) f.push_back(0);
    }
    return f;
}

// Uncompressed (stored-deflate) RGBA PNG; test output only.
bool write_test_png(const std::string& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) {
    std::vector<uint8_t> raw;
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba.begin() + static_cast<std::ptrdiff_t>(y) * w * 4,
                   rgba.begin() + static_cast<std::ptrdiff_t>(y + 1) * w * 4);
    }
    std::vector<uint8_t> z = {0x78, 0x01};
    for (size_t i = 0; i < raw.size(); i += 65535) {
        const size_t n = std::min<size_t>(65535, raw.size() - i);
        z.push_back(static_cast<uint8_t>(i + n == raw.size() ? 1 : 0));
        z.push_back(static_cast<uint8_t>(n));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n));
        z.push_back(static_cast<uint8_t>(~n >> 8));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(i), raw.begin() + static_cast<std::ptrdiff_t>(i + n));
    }
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) {
        a = (a + c) % 65521u;
        b = (b + a) % 65521u;
    }
    for (int s = 24; s >= 0; s -= 8) z.push_back(static_cast<uint8_t>(((b << 16) | a) >> s));
    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    const auto chunk = [&out](const char* type, const std::vector<uint8_t>& d) {
        std::vector<uint8_t> c(8, 0);
        put_be32(c, 0, static_cast<uint32_t>(d.size()));
        std::memcpy(c.data() + 4, type, 4);
        c.insert(c.end(), d.begin(), d.end());
        const uint32_t crc = alamo::crc32(c.data() + 4, c.size() - 4);
        c.resize(c.size() + 4);
        put_be32(c, c.size() - 4, crc);
        out.insert(out.end(), c.begin(), c.end());
    };
    std::vector<uint8_t> ihdr(13, 0);
    put_be32(ihdr, 0, w);
    put_be32(ihdr, 4, h);
    ihdr[8] = 8;
    ihdr[9] = 6;
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", {});
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const bool ok = std::fwrite(out.data(), 1, out.size(), fp) == out.size();
    std::fclose(fp);
    return ok;
}

// Draws `lines` (face, point size, text) with the system rasteriser at 768 lines into a dark RGBA image.
void render_font_sample(const std::string& path, const std::vector<std::tuple<std::string, float, std::u32string>>& lines) {
    auto sys = make_system_rasterizer();
    FontCache fc(*sys);
    const uint32_t W = 560, H = 24 * static_cast<uint32_t>(lines.size()) + 8;
    std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4, 0);
    for (size_t i = 3; i < px.size(); i += 4) px[i - 3] = 16, px[i - 2] = 20, px[i - 1] = 28, px[i] = 255;
    int32_t baseline = 22;
    for (const auto& [face, pt, text] : lines) {
        const int32_t f = fc.font(face, pt, 768);
        int32_t pen = 8;
        for (char32_t c : text) {
            const FontCache::Glyph* g = fc.glyph(f, c);
            if (!g) continue;
            const std::vector<uint8_t>& page = fc.page_rgba(g->page);
            for (uint32_t y = 0; y < g->height; ++y)
                for (uint32_t x = 0; x < g->width; ++x) {
                    const int32_t dx = pen + g->origin_x + static_cast<int32_t>(x);
                    const int32_t dy = baseline - g->origin_y + static_cast<int32_t>(y);
                    if (dx < 0 || dy < 0 || dx >= static_cast<int32_t>(W) || dy >= static_cast<int32_t>(H)) continue;
                    const uint32_t cov = page[((static_cast<size_t>(g->y + y) * fc.page_size()) + g->x + x) * 4 + 3];
                    uint8_t* d = &px[(static_cast<size_t>(dy) * W + static_cast<size_t>(dx)) * 4];
                    const uint32_t col[3] = {232, 196, 64};  // menu gold
                    for (int k = 0; k < 3; ++k) d[k] = static_cast<uint8_t>((col[k] * cov + d[k] * (255u - cov)) / 255u);
                }
            pen += g->advance;
        }
        baseline += 24;
    }
    CHECK(write_test_png(path, W, H, px));
    std::printf("font sample: %s\n", path.c_str());
}

void test_game_fonts() {
    if (alamo::test::run_synthetic_part()) {
        // Embedded sfnt blobs are found between arbitrary bytes; a bogus 00 01 00 00 header is rejected.
        const std::vector<uint8_t> font = make_test_sfnt(u"Test Family Bold", u"TestFamily-Bold");
        std::vector<uint8_t> blob(37, 0xCC);
        blob.insert(blob.end(), {0, 1, 0, 0, 0, 5, 0, 64, 0, 2, 0, 16});  // header only, no table directory
        blob.insert(blob.end(), 64, 0x11);
        const size_t at = blob.size();
        blob.insert(blob.end(), font.begin(), font.end());
        blob.insert(blob.end(), 29, 0xEE);
        const std::vector<TrueTypeFontInfo> found = find_truetype_fonts(blob.data(), blob.size());
        CHECK(found.size() == 1);
        if (found.size() == 1) {
            CHECK(found[0].offset == at && found[0].size == font.size());
            CHECK(found[0].family == "Test Family Bold" && found[0].full_name == "TestFamily-Bold" && found[0].weight == 400);
        }
        CHECK(find_truetype_fonts(font.data(), font.size() - 8).empty());  // truncated table -> rejected
        CHECK(!find_game_font("TestFamily-Bold"));
    }

    if (!alamo::test::run_retail_part()) return;
    const char* foc = std::getenv("ALAMO_FOC_DATA");
    if (!foc) {
        std::printf("game fonts: skipped (ALAMO_FOC_DATA not set)\n");
        return;
    }
#ifdef _WIN32
    const std::string logs = ::alamo::test::artifact_dir() + "/";
    const std::vector<std::tuple<std::string, float, std::u32string>> sample = {
        {"EmpireAtWar-Bold", 10.0f, U"Main Menu  Tutorial  Single Player"},
        {"EmpireAtWar-Bold", 8.0f, U"Load Game  Options  Exit Game"},
        {"EmpireAtWar-Medium", 8.0f, U"$ 13,000  $ 668  $ 420  Kuat  Coruscant"},  // '$' = credits sign
        {"EmpireAtWar-light", 8.0f, U"EmpireAtWar-light 0123456789"},
        {"EmpireAtWar-Medium", 9.0f, U"$ ¢ £ ¤ ¥ € ƒ ∙ © ® ° §"},
    };
    // Before: nothing registered -> Windows substitutes the EmpireAtWar faces (unless they are installed system-wide).
    render_font_sample(logs + "ui_font_before.png", sample);
    const char* eaw = std::getenv("ALAMO_EAW_DATA");
    const std::vector<GameFont> added = register_game_fonts({foc, eaw ? eaw : ""});
    for (const GameFont& g : added) std::printf("game font %s (%s, %u) <- %s\n", g.full_name.c_str(), g.family.c_str(), static_cast<unsigned>(g.weight),
                                               g.source.c_str());
    for (const char* face : {"EmpireAtWar-Medium", "EmpireAtWar-Bold", "EmpireAtWar-light", "empireatwar-stencil"}) {
        GameFont g;
        CHECK(find_game_font(face, &g));
        CHECK(g.family.rfind("Empire At War", 0) == 0);
    }
    CHECK(register_game_fonts({foc}).empty());  // idempotent
    CHECK(registered_game_fonts().size() >= 4);
    // The GDI rasteriser now opens the real faces: no substitution, Bold at its own weight.
    auto sys = make_system_rasterizer();
    FontCache fc(*sys);
    for (const char* face : {"EmpireAtWar-Medium", "EmpireAtWar-Bold", "EmpireAtWar-light"}) {
        const int32_t f = fc.font(face, 8.0f, 768);
        CHECK(f >= 0);
        if (f < 0) continue;
        std::printf("game font '%s' -> actual '%s', %d px\n", face, fc.metrics(f).actual_face.c_str(), fc.metrics(f).pixel_height);
        CHECK(fc.metrics(f).actual_face == face && fc.measure(f, U"Main Menu") > 0);
    }
    CHECK(fc.substitutions() == 0);
    // #1597: the event column requests bold on the Medium face. At 1440p the
    // difference in advances affects where the next word wraps.
    const int32_t plain = fc.font("EmpireAtWar-Medium", 6, 1440);
    const int32_t event_font = fc.component_font("EmpireAtWar-Medium", 6, FontUse::Text, 1440);
    CHECK(plain >= 0 && event_font >= 0 && fc.measure(event_font, U"Difficulty") > fc.measure(plain, U"Difficulty"));
    // The faces differ from Arial (small caps: lower-case 'a' is a capital-height glyph).
    const int32_t eaw_f = fc.font("EmpireAtWar-Bold", 20.0f, 768), arial = fc.font("Arial", 20.0f, 768);
    const FontCache::Glyph* ga = fc.glyph(eaw_f, U'a');
    const FontCache::Glyph* gA = fc.glyph(eaw_f, U'A');
    const FontCache::Glyph* ra = fc.glyph(arial, U'a');
    const FontCache::Glyph* rA = fc.glyph(arial, U'A');
    CHECK(ga && gA && ra && rA);
    if (ga && gA && ra && rA) {
        std::printf("glyph heights: EaW a=%u A=%u, Arial a=%u A=%u\n", ga->height, gA->height, ra->height, rA->height);
        CHECK(ga->height * rA->height > ra->height * gA->height);  // small caps: taller lower case than Arial's
    }
    render_font_sample(logs + "ui_font_after.png", sample);
#endif
}

// #731 the reinforcement-point region rings (0x53d860 [H], docs/re/REINFORCE_REGION.md).
// ledger: verifies GameObjectType.Reinforcement_Region_Blob_Name
void test_reinforce_regions() {
    ReinforceRegions rr;
    std::vector<ReinforceRegionPoint> pts(3);
    pts[0].id = 5;
    pts[0].position = {100, 200, 3};
    pts[0].material = "Reinforcement_Point_Radius_Overlay";
    pts[0].radius = 250.0f;
    pts[0].allied = true;
    pts[1] = pts[0];
    pts[1].id = 6;
    pts[1].allied = false;  // an enemy's point: never
    pts[2] = pts[0];
    pts[2].id = 7;
    pts[2].material.clear();  // no Reinforcement_Region_Blob_Name: never
    // list shut, nothing placed: nothing shown
    ReinforceRegionStep s = rr.update(pts, true, false, false);
    CHECK(s.blobs.empty() && s.start.empty() && s.stop.empty());
    // list open: the allied point's ring (2 x radius wide: half-size = radius, land) and its effect starts once
    s = rr.update(pts, true, true, false);
    CHECK(s.blobs.size() == 1 && s.start == std::vector<uint32_t>{5} && s.stop.empty());
    CHECK(s.blobs.size() == 1 && s.blobs[0].id == 5 && s.blobs[0].radius == 250.0f && s.blobs[0].land &&
          s.blobs[0].material == "Reinforcement_Point_Radius_Overlay" && s.blobs[0].center.x == 100.0f);
    s = rr.update(pts, true, true, false);
    CHECK(s.blobs.size() == 1 && s.start.empty() && s.stop.empty());
    // list shut but a drop point being picked: still shown
    s = rr.update(pts, true, false, true);
    CHECK(s.blobs.size() == 1 && s.start.empty() && s.stop.empty());
    // both off: hidden, the effect cleared
    s = rr.update(pts, true, false, false);
    CHECK(s.blobs.empty() && s.start.empty() && s.stop == std::vector<uint32_t>{5});
    // space: never (land-only blob builder)
    s = rr.update(pts, false, true, true);
    CHECK(s.blobs.empty() && s.start.empty() && s.stop.empty());
    // a shown point that goes away (destroyed, captured by the enemy) stops
    s = rr.update(pts, true, true, false);
    CHECK(s.start == std::vector<uint32_t>{5});
    pts[0].allied = false;
    s = rr.update(pts, true, true, false);
    CHECK(s.blobs.empty() && s.stop == std::vector<uint32_t>{5});
    CHECK(kReinforceRegionPulseColor == 2.0f && kReinforceRegionPulseSeconds == 3.0f);
}

void test_world() {
    const ComponentTable t = hud_test::load_table();
    const TextureAtlas atlas = hud_test::make_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    std::vector<HudTypeInfo> types(3);
    types[0].gui_bracket_size = 0;  // small
    types[1].gui_bracket_size = 2;  // large
    types[1].select_box_scale = 30.0f;
    types[1].scale = 2.0f;
    types[2].gui_bracket_size = -1;
    types[2].space_class = BracketSize::Large;
    types[2].land_class = BracketSize::Small;
    CHECK(bracket_size(types[0], false) == BracketSize::Small && bracket_size(types[1], true) == BracketSize::Large &&
          bracket_size(types[2], false) == BracketSize::Large && bracket_size(types[2], true) == BracketSize::Small);
    // Default class for GUI_Bracket_Size -1 (P2 data check): the category sets that the shipped files leave at -1.
    {
        using S = std::vector<std::string_view>;
        auto cls = [](const S& cats) { return derive_bracket_classes(cats); };
        // Space: fighters / bombers small; corvettes, frigates medium; capitals, supers, starbases, structures large.
        CHECK(cls(S{"AntiBomber", "Fighter"}).space == BracketSize::Small && cls(S{"AntiCapital", "Bomber"}).space == BracketSize::Small);
        CHECK(cls(S{"Fighter", "SpaceHero"}).space == BracketSize::Small && cls(S{"fighter"}).space == BracketSize::Small);
        CHECK(cls(S{"AntiBomber", "AntiFighter", "Corvette"}).space == BracketSize::Medium);
        CHECK(cls(S{"AntiCorvette", "Frigate"}).space == BracketSize::Medium);
        CHECK(cls(S{"AntiFrigate", "Capital"}).space == BracketSize::Large && cls(S{"Capital"}).space == BracketSize::Large);
        CHECK(cls(S{"Super"}).space == BracketSize::Large && cls(S{" Structure "}).space == BracketSize::Large);
        // Land: infantry small; vehicles and air medium; structures large.
        CHECK(cls(S{"AntiVehicle", "Infantry"}).land == BracketSize::Small && cls(S{"Wall"}).land == BracketSize::Medium);
        CHECK(cls(S{"AntiInfantry", "Vehicle"}).land == BracketSize::Medium && cls(S{"Air"}).land == BracketSize::Medium);
        CHECK(cls(S{"LandHero"}).land == BracketSize::Medium && cls(S{}).land == BracketSize::Medium);
        CHECK(cls(S{"AntiInfantry", "Structure"}).land == BracketSize::Large);
        // The names the earlier rule looked for (SpaceStructure / SuperWeapon) are not GameObjectCategoryType names.
        CHECK(cls(S{"SuperWeapon"}).space == BracketSize::Medium && cls(S{"SpaceStructure"}).space == BracketSize::Medium);
    }
    WorldHud wh;
    wh.bind(t);
    for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}, std::pair{1280u, 1024u}}) {
        const HudCanvas cv = HudCanvas::make(w, h);
        WorldHudContext ctx;
        ctx.canvas = &cv;
        ctx.view = top_view(w, h);
        HudUnit u;
        u.id = 7;
        u.type = 0;
        u.owner = 0;
        u.position = {100, 50, 0};
        u.radius = 20.0f;
        u.health = 0.5f;
        u.selected = true;
        u.control_group = 3;
        HudDrawList dl;
        std::vector<SelectionBlob> blobs;
        wh.build(ctx, std::span<const HudUnit>(&u, 1), types, atlas, fonts, dl, &blobs);
        CHECK(wh.stats().brackets == 1 && wh.stats().bars == 1 && wh.stats().group_numbers == 1 && blobs.empty());
        {  // R5 stealth (ABILITY_VISUALS 1.4): a hostile stealthed unit shows no health bars; an own stealthed one keeps them
            HudUnit hs = u;
            hs.owner = 1;
            hs.stealthed = true;
            HudDrawList dl2;
            wh.build(ctx, std::span<const HudUnit>(&hs, 1), types, atlas, fonts, dl2, nullptr);
            CHECK(wh.stats().bars == 0);
            hs.stealthed = false;
            wh.build(ctx, std::span<const HudUnit>(&hs, 1), types, atlas, fonts, dl2, nullptr);
            CHECK(wh.stats().bars == 1);
            hs.owner = 0;
            hs.stealthed = true;
            wh.build(ctx, std::span<const HudUnit>(&hs, 1), types, atlas, fonts, dl2, nullptr);
            CHECK(wh.stats().bars == 1);
            HudDrawList dl3;  // restore the stats for the checks below (the first list keeps its quads)
            std::vector<SelectionBlob> blobs3;
            wh.build(ctx, std::span<const HudUnit>(&u, 1), types, atlas, fonts, dl3, &blobs3);
        }
        // Bracket pieces symmetric about the projected centre, at the left / right bound, 6 x 16 units each.
        float sx = 0, sy = 0;
        CHECK(project(ctx.view, u.position, sx, sy));
        const auto quads = dl.items(0, HudList::Alpha);
        CHECK(quads.size() == 4);  // 2 bracket pieces + bar frame + bar fill
        if (quads.size() == 4) {
            const Vec2f c = cv.pixel_to_canvas(sx, sy);
            const float l = 0.5f * (quads[0].min.x + quads[0].max.x), r = 0.5f * (quads[1].min.x + quads[1].max.x);
            CHECK(near(0.5f * (l + r), c.x, 1e-2f) && near(0.5f * (quads[0].min.y + quads[0].max.y), c.y, 1e-2f));
            CHECK(near(quads[0].max.x - quads[0].min.x, 6.0f) && near(quads[0].max.y - quads[0].min.y, 16.0f));
            CHECK(quads[0].page == kHudPageAtlas && quads[0].color == (Rgba8{0, 255, 0, 255}));
            // Expected separation: the sphere radius projected (top view: 20 world units at depth 1000).
            const UnitScreenBounds b = unit_screen_bounds(ctx.view, u, types[0]);
            CHECK(near((r - l) / cv.units_per_pixel_x, 2.0f * b.radius_px, 1e-2f));
            // Smooth health bar at 50 %: the fill is half the frame's width, left-aligned, above the bracket.
            const HudQuad& frame = quads[2];
            const HudQuad& fill = quads[3];
            CHECK(near(frame.max.x - frame.min.x, 34.0f) && near(fill.max.x - fill.min.x, 17.0f) && near(fill.min.x, frame.min.x));
            CHECK(frame.min.y > quads[0].min.y);
            CHECK(near(fill.uv1.x - fill.uv0.x, 0.5f * 34.0f / 256.0f, 1e-5f));
        }
        // #1058 control-group digit: at the health bar's anchor (0x2e7fd0) + st_control_group Text_Offset (0, -32) [H],
        // canvas +Y up, so 32 units below the bar's centre, not above the unit [M].
        const auto txt = dl.items(0, HudList::Text);
        CHECK(!txt.empty());
        if (!txt.empty() && quads.size() == 4) {
            float x0 = txt[0].min.x, x1 = txt[0].max.x, y0 = txt[0].min.y, y1 = txt[0].max.y;
            for (const HudQuad& q : txt) {
                x0 = std::min(x0, q.min.x);
                x1 = std::max(x1, q.max.x);
                y0 = std::min(y0, q.min.y);
                y1 = std::max(y1, q.max.y);
            }
            const Vec2f bar{0.5f * (quads[2].min.x + quads[2].max.x), 0.5f * (quads[2].min.y + quads[2].max.y)};
            CHECK(near(0.5f * (x0 + x1), bar.x, 2.0f));
            CHECK(near(0.5f * (y0 + y1), bar.y - 32.0f, 6.0f));
            CHECK(y1 < quads[2].min.y);  // below the bar
        }
        // Constant size: farther away the pieces keep their size, the separation shrinks.
        HudUnit far_u = u;
        far_u.position = {100, 50, -3000};
        HudDrawList dl2;
        wh.build(ctx, std::span<const HudUnit>(&far_u, 1), types, atlas, fonts, dl2, nullptr);
        const auto q2 = dl2.items(0, HudList::Alpha);
        CHECK(q2.size() == 4);
        if (q2.size() == 4 && quads.size() == 4) {
            CHECK(near(q2[0].max.x - q2[0].min.x, 6.0f) && near(q2[0].max.y - q2[0].min.y, 16.0f));
            CHECK((q2[1].min.x - q2[0].min.x) < (quads[1].min.x - quads[0].min.x));
        }
        // Off-screen and behind the camera: nothing drawn, counted.
        HudUnit off = u;
        off.position = {5000, 0, 0};
        HudUnit behind = u;
        behind.position = {0, 0, 2000};
        const HudUnit two[2] = {off, behind};
        HudDrawList dl3;
        wh.build(ctx, two, types, atlas, fonts, dl3, nullptr);
        CHECK(wh.stats().brackets == 0 && wh.stats().offscreen == 2 && dl3.total() == 0);
        // Large class picks st_bracket_large; selection blob for an own selected unit with Select_Box_Scale.
        HudUnit big = u;
        big.type = 1;
        big.control_group = -1;
        big.shield = 1.0f;
        HudDrawList dl4;
        blobs.clear();
        wh.build(ctx, std::span<const HudUnit>(&big, 1), types, atlas, fonts, dl4, &blobs);
        CHECK(dl4.items(0, HudList::Alpha).size() >= 2 && near(dl4.items(0, HudList::Alpha)[0].max.y - dl4.items(0, HudList::Alpha)[0].min.y, 32.0f));
        CHECK(wh.stats().bars == 2);
        // #1121 (0x3c2710 -> 0x13a460 [H]): the space blob is s = 30 x 2 = 60 wide too, half-size 30.
        CHECK(blobs.size() == 1 && blobs[0].radius == 30.0f && blobs[0].material.empty() && !blobs[0].land);
        ctx.land = true;
        ctx.selection_material = [](int32_t, bool land, bool, bool garrison) {
            return std::string(land ? (garrison ? "Selection_Garrison_Land" : "Selection_Rebel_Land") : "x");
        };
        blobs.clear();
        wh.build(ctx, std::span<const HudUnit>(&big, 1), types, atlas, fonts, dl4, &blobs);
        CHECK(blobs.size() == 1 && blobs[0].land && blobs[0].material == "Selection_Rebel_Land");
        {  // #1081 (0x3c1f90 / 0x33e4d0 [H]): a flagged (spawned / start-force) unit's blob asks for the garrison material
            HudUnit flagged = big;
            flagged.garrison_flag = true;
            blobs.clear();
            wh.build(ctx, std::span<const HudUnit>(&flagged, 1), types, atlas, fonts, dl4, &blobs);
            CHECK(blobs.size() == 1 && blobs[0].material == "Selection_Garrison_Land");
        }
        {  // #731 (0x3c1f90 / 0x3c19c0 / 0x3c2710 [H]): the blobs take the owner faction's Selection_Blob_RGBA; a type with
           // Highlight_Blob_Material_Name gets a second ring while it is the local player's, selected or not, and not
           // inside a container. An enemy's hero gets none.
            // ledger: verifies Faction.Selection_Blob_RGBA
            // ledger: verifies GameObjectType.Highlight_Blob_Material_Name
            std::vector<HudTypeInfo> ht = types;
            ht[1].highlight_blob_material = "Highlight_Rebel_Hero";
            WorldHudContext hc = ctx;
            hc.selection_color = [](int32_t owner) { return owner == 0 ? Rgba8{0, 255, 0, 255} : Rgba8{255, 128, 0, 255}; };
            HudUnit hero = big;
            std::vector<SelectionBlob> hbl;
            hbl.clear();
            wh.build(hc, std::span<const HudUnit>(&hero, 1), ht, atlas, fonts, dl4, &hbl);
            CHECK(hbl.size() == 2 && wh.stats().blobs == 1 && wh.stats().highlight_blobs == 1);
            CHECK(hbl.size() == 2 && !hbl[0].highlight && hbl[0].material == "Selection_Rebel_Land" &&
                  hbl[0].color == (Rgba8{0, 255, 0, 255}));
            CHECK(hbl.size() == 2 && hbl[1].highlight && hbl[1].material == "Highlight_Rebel_Hero" && hbl[1].id == hero.id &&
                  hbl[1].radius == 30.0f && hbl[1].land && hbl[1].color == (Rgba8{0, 255, 0, 255}));
            hero.selected = false;  // not selected: the highlight ring alone
            hbl.clear();
            wh.build(hc, std::span<const HudUnit>(&hero, 1), ht, atlas, fonts, dl4, &hbl);
            CHECK(hbl.size() == 1 && hbl[0].highlight);
            hero.contained = true;  // in a transport / garrison (+0x3a7): none
            hbl.clear();
            wh.build(hc, std::span<const HudUnit>(&hero, 1), ht, atlas, fonts, dl4, &hbl);
            CHECK(hbl.empty());
            hero.contained = false;
            hero.owner = 1;  // an enemy's hero: none
            hbl.clear();
            wh.build(hc, std::span<const HudUnit>(&hero, 1), ht, atlas, fonts, dl4, &hbl);
            CHECK(hbl.empty() && wh.stats().highlight_blobs == 0);
            hero.owner = 0;
            hc.cinematic = true;  // a cinematic hides it
            hbl.clear();
            wh.build(hc, std::span<const HudUnit>(&hero, 1), ht, atlas, fonts, dl4, &hbl);
            CHECK(hbl.empty());
        }
        // #1019 (0x3c2710 / 0x12f570 [H]): the land blob is Select_Box_Scale x Scale_Factor wide (30 x 2 = 60), half-size 30;
        // space the same (#1121).
        CHECK(blobs.size() == 1 && blobs[0].radius == 30.0f);
        CHECK(selection_blob_radius(types[1], true) == 30.0f && selection_blob_radius(types[1], false) == 30.0f);
        {  // #1081 (selection add 0x2bd360 [H]: a member is selected as its TEAM container): a selected squad whose members
           // have no Select_Box_Scale emits one blob, its container's, at the container; not one per soldier, not none.
            HudUnit squad[3];
            for (uint32_t i = 0; i < 3; ++i) {
                squad[i] = u;  // the soldiers (type 0: no Select_Box_Scale) of container 10 (type 1: Select_Box_Scale 30 x 2)
                squad[i].id = 11 + i;
                squad[i].team = 10;
                squad[i].team_type = 1;
                squad[i].team_position = {40, 60, 0};
                squad[i].position = {45.0f + 5.0f * static_cast<float>(i), 60, 0};
            }
            blobs.clear();
            wh.build(ctx, squad, types, atlas, fonts, dl4, &blobs);
            CHECK(blobs.size() == 1 && wh.stats().blobs == 1);
            CHECK(blobs.size() == 1 && blobs[0].id == 10 && blobs[0].radius == 30.0f && blobs[0].land && blobs[0].center.x == 40.0f);
            {  // #1057 (0x31de70 / 0x2e7fd0 [H]): one status record for the squad, its container's: no bracket or bar per
               // soldier, one health bar at the members' mean health (1, 0.5, 0 -> 0.5), centred on the container's position
               // + camera-up x Team_Healthbar_Offset (20) x GUI_Bounds_Scale, and one control-group digit.
                const float hs[3] = {1.0f, 0.5f, 0.0f};
                for (uint32_t i = 0; i < 3; ++i) squad[i].health = hs[i];
                HudDrawList dr;
                wh.build(ctx, squad, types, atlas, fonts, dr, nullptr);
                CHECK(wh.stats().team_records == 1 && wh.stats().brackets == 0 && wh.stats().bars == 1 && wh.stats().group_numbers == 1);
                const auto rq = dr.items(0, HudList::Alpha);
                CHECK(rq.size() == 2);  // the bar's frame and fill
                if (rq.size() == 2) {
                    const float lift = 20.0f * types[1].bounds_scale;
                    float ax = 0, ay = 0;
                    CHECK(project(ctx.view, squad[0].team_position + ctx.view.up * lift, ax, ay));
                    const Vec2f a = cv.pixel_to_canvas(ax, ay);
                    CHECK(near(0.5f * (rq[0].min.x + rq[0].max.x), a.x, 1e-2f) && near(0.5f * (rq[0].min.y + rq[0].max.y), a.y, 1e-2f));
                    CHECK(near(rq[1].max.x - rq[1].min.x, 0.5f * (rq[0].max.x - rq[0].min.x - 2.0f), 1e-2f));
                    // #1058: the squad's one digit sits 32 canvas units below the record's anchor.
                    const auto st = dr.items(0, HudList::Text);
                    CHECK(!st.empty());
                    if (!st.empty()) {
                        float y0 = st[0].min.y, y1 = st[0].max.y;
                        for (const HudQuad& q : st) {
                            y0 = std::min(y0, q.min.y);
                            y1 = std::max(y1, q.max.y);
                        }
                        CHECK(near(0.5f * (y0 + y1), a.y - 32.0f, 6.0f));
                    }
                }
                ctx.team_healthbar_offset = 40.0f;  // GameConstants Team_Healthbar_Offset moves it
                HudDrawList dr2;
                wh.build(ctx, squad, types, atlas, fonts, dr2, nullptr);
                CHECK(dr2.items(0, HudList::Alpha).size() == 2 && rq.size() == 2 &&
                      std::fabs(dr2.items(0, HudList::Alpha)[0].min.y - rq[0].min.y) > 1.0f);
                ctx.team_healthbar_offset = 20.0f;
                for (HudUnit& m : squad) m.selected = false;  // nothing selected or hovered: no record
                wh.build(ctx, squad, types, atlas, fonts, dr2, nullptr);
                CHECK(wh.stats().team_records == 0 && wh.stats().bars == 0);
                squad[2].hovered = true;  // a hovered member shows the squad's record
                wh.build(ctx, squad, types, atlas, fonts, dr2, nullptr);
                CHECK(wh.stats().team_records == 1 && wh.stats().bars == 1);
                squad[2].hovered = false;
                for (HudUnit& m : squad) m.selected = true;
                for (HudUnit& m : squad) m.health = 0.5f;
            }
            squad[1].selected = false;  // one soldier selected: still the one squad blob
            squad[2].selected = false;
            blobs.clear();
            wh.build(ctx, squad, types, atlas, fonts, dl4, &blobs);
            CHECK(blobs.size() == 1 && blobs[0].id == 10);
            // A member whose type has its own Select_Box_Scale under a container without one (a space squadron) keeps its own.
            HudUnit fighter = squad[0];
            fighter.type = 1;
            fighter.team_type = 0;
            blobs.clear();
            wh.build(ctx, std::span<const HudUnit>(&fighter, 1), types, atlas, fonts, dl4, &blobs);
            CHECK(blobs.size() == 1 && blobs[0].id == 11 && blobs[0].center.x == 45.0f);
            // No team: the member's own rule (no Select_Box_Scale, no blob).
            squad[0].team = 0;
            blobs.clear();
            wh.build(ctx, std::span<const HudUnit>(&squad[0], 1), types, atlas, fonts, dl4, &blobs);
            CHECK(blobs.empty());
        }
        ctx.targeting_active = true;
        blobs.clear();
        wh.build(ctx, std::span<const HudUnit>(&big, 1), types, atlas, fonts, dl4, &blobs);
        CHECK(blobs.empty());
        // Enemy hover: red bracket, no blob.
        ctx.targeting_active = false;
        HudUnit enemy = u;
        enemy.owner = 2;
        enemy.selected = false;
        enemy.hovered = true;
        HudDrawList dl5;
        blobs.clear();
        wh.build(ctx, std::span<const HudUnit>(&enemy, 1), types, atlas, fonts, dl5, &blobs);
        CHECK(blobs.empty() && !dl5.items(0, HudList::Alpha).empty() && dl5.items(0, HudList::Alpha)[0].color.r == 255 &&
              dl5.items(0, HudList::Alpha)[0].color.g == 64);
        // Hidden interface: nothing.
        ctx.interface_hidden = true;
        HudDrawList dl6;
        wh.build(ctx, std::span<const HudUnit>(&u, 1), types, atlas, fonts, dl6, nullptr);
        CHECK(dl6.total() == 0);
    }
    // [port: Gabriel playtest] vanilla bracket textures are in no atlas: no stand-in boxes (they read as a thick "II");
    // without a host radius the bounds come from Select_Box_Scale x Scale_Factor, not 10 units.
    {
        const HudCanvas cv = HudCanvas::make(1024, 768);
        WorldHudContext ctx;
        ctx.canvas = &cv;
        ctx.view = top_view(1024, 768);
        TextureAtlas empty_atlas;
        empty_atlas.texture_width = empty_atlas.texture_height = 256;
        HudUnit u;
        u.type = 1;  // large, Select_Box_Scale 30 x Scale_Factor 2
        u.owner = 0;
        u.position = {100, 50, 0};
        u.selected = true;
        HudDrawList dl;
        wh.build(ctx, std::span<const HudUnit>(&u, 1), types, empty_atlas, fonts, dl, nullptr);
        CHECK(wh.stats().brackets == 1 && wh.stats().bars == 1);
        for (const HudQuad& q : dl.items(0, HudList::Alpha))  // only the bar (frame + fill) remains, both flat and thin
            CHECK(q.max.y - q.min.y < 10.0f);
        HudUnit with_r = u;
        with_r.radius = 60.0f;
        CHECK(near(unit_screen_bounds(ctx.view, u, types[1]).radius_px, unit_screen_bounds(ctx.view, with_r, types[1]).radius_px,
                   1e-3f));
        HudUnit plain = u;
        plain.type = 0;  // no Select_Box_Scale: 10 units
        HudUnit ten = plain;
        ten.radius = 10.0f;
        CHECK(near(unit_screen_bounds(ctx.view, plain, types[0]).radius_px, unit_screen_bounds(ctx.view, ten, types[0]).radius_px,
                   1e-3f));
        // Unit icon (host-flagged, one per squadron): drawn unselected, above the unit, own / hostile frame colours (#1148).
        std::vector<HudTypeInfo> icon_types = types;
        icon_types[0].icon_name = "i_button_ni_starviper.tga";
        icon_types[0].squadron_member = true;
        HudUnit sq = plain;
        sq.selected = false;
        sq.unit_icon = true;
        sq.health = 0.5f;
        HudDrawList dl2;
        wh.build(ctx, std::span<const HudUnit>(&sq, 1), icon_types, empty_atlas, fonts, dl2, nullptr);
        CHECK(wh.stats().unit_icons == 1 && wh.stats().brackets == 0);
        float isx = 0, isy = 0;
        CHECK(project(ctx.view, sq.position, isx, isy));
        const Vec2f icon_at = cv.pixel_to_canvas(isx, isy);
        bool own = false;
        for (const HudQuad& q : dl2.items(0, HudList::Alpha)) {
            CHECK(q.min.y > icon_at.y);  // everything above the unit (+Y up)
            own = own || q.color == ctx.unit_icon_own;
        }
        CHECK(own);
        sq.owner = 5;
        HudDrawList dl3;
        wh.build(ctx, std::span<const HudUnit>(&sq, 1), icon_types, empty_atlas, fonts, dl3, nullptr);
        bool hostile_frame = false;
        for (const HudQuad& q : dl3.items(0, HudList::Alpha)) hostile_frame = hostile_frame || q.color == ctx.unit_icon_hostile;
        CHECK(hostile_frame);
        // #1059: in land an ordinary squad gets no unit icon, selected or not; a hero only inside a container.
        {
            WorldHudContext land = ctx;
            land.land = true;
            HudUnit ls = sq;
            ls.owner = ctx.local_player;
            for (bool sel : {false, true}) {
                ls.selected = sel;
                HudDrawList dl5;
                wh.build(land, std::span<const HudUnit>(&ls, 1), icon_types, empty_atlas, fonts, dl5, nullptr);
                CHECK(wh.stats().unit_icons == 0);
            }
            std::vector<HudTypeInfo> hero_types = icon_types;
            hero_types[0].is_hero = true;
            ls.selected = false;
            HudDrawList dl6;
            wh.build(land, std::span<const HudUnit>(&ls, 1), hero_types, empty_atlas, fonts, dl6, nullptr);
            CHECK(wh.stats().unit_icons == 0);  // a hero in the open
            ls.contained = true;
            wh.build(land, std::span<const HudUnit>(&ls, 1), hero_types, empty_atlas, fonts, dl6, nullptr);
            CHECK(wh.stats().unit_icons == 1);  // a hero inside a transport / garrison
            hero_types[0].is_hero = false;
            hero_types[0].generic_hero = true;
            wh.build(land, std::span<const HudUnit>(&ls, 1), hero_types, empty_atlas, fonts, dl6, nullptr);
            CHECK(wh.stats().unit_icons == 1);
            CHECK(!land_unit_icon(sq, icon_types[0]) && land_unit_icon(ls, hero_types[0]));
        }
        // QA U7: a squadron of four (a hangar launch: one participant per fighter) + a lone ship = two markers, the
        // squadron's at the centre of its members with their mean health; a unit without a link has none.
        std::vector<HudUnit> fleet(6, plain);
        const float xs[6] = {100.0f, 110.0f, 120.0f, 130.0f, 300.0f, 400.0f};
        const float hs[6] = {1.0f, 0.5f, 1.0f, 0.5f, 1.0f, 1.0f};
        for (uint32_t i = 0; i < 6; ++i) {
            fleet[i].id = 10u + i;
            fleet[i].selected = false;
            fleet[i].position.x = xs[i];
            fleet[i].health = hs[i];
            fleet[i].unit_icon = true;  // stale flag: cleared
        }
        const std::vector<UnitIconLink> links = {{10, 10}, {11, 10}, {12, 10}, {13, 10}, {14, 14}, {99, 99}};
        assign_unit_icons(fleet, links);
        CHECK(fleet[0].unit_icon && fleet[0].icon_anchored && near(fleet[0].icon_anchor.x, 115.0f, 1e-3f) &&
              near(fleet[0].icon_health, 0.75f, 1e-5f));
        CHECK(!fleet[1].unit_icon && !fleet[2].unit_icon && !fleet[3].unit_icon);
        CHECK(fleet[4].unit_icon && near(fleet[4].icon_anchor.x, 300.0f, 1e-3f));
        CHECK(!fleet[5].unit_icon);
        HudDrawList dl4;
        wh.build(ctx, fleet, icon_types, empty_atlas, fonts, dl4, nullptr);
        CHECK(wh.stats().unit_icons == 2);
        // The first member gone: the next one carries the marker, still at the centre of those left.
        fleet.erase(fleet.begin());
        assign_unit_icons(fleet, links);
        CHECK(fleet[0].id == 11u && fleet[0].unit_icon && near(fleet[0].icon_anchor.x, 120.0f, 1e-3f));
        // #2276 (0x311ab0 [H]): an enemy squadron's icon and bar are gone once every member is in the fog, and stay while one
        // is seen. The player's own always show.
        const auto icons = [&](int32_t owner, uint32_t seen) {
            std::vector<HudUnit> squad(fleet.begin(), fleet.begin() + 3);
            for (HudUnit& m : squad) {
                m.owner = owner;
                m.fog_hidden = m.id != seen;
            }
            assign_unit_icons(squad, links);
            HudDrawList dl7;
            wh.build(ctx, squad, icon_types, empty_atlas, fonts, dl7, nullptr);
            return std::pair(wh.stats().unit_icons, dl7.items(0, HudList::Alpha).size());
        };
        CHECK(icons(5, 0) == std::pair(0u, size_t{0}));
        CHECK(icons(5, 13).first == 1);
        CHECK(icons(ctx.local_player, 0).first == 1);
        // 0x31de70 [H]: nor does a selected or hovered object keep its brackets and bars in the fog.
        HudUnit target = plain;
        target.owner = 5;
        target.selected = target.hovered = true;
        for (const bool fogged : {false, true}) {
            target.fog_hidden = fogged;
            HudDrawList dl8;
            wh.build(ctx, std::span<const HudUnit>(&target, 1), types, empty_atlas, fonts, dl8, nullptr);
            CHECK((wh.stats().brackets + wh.stats().bars == 0) == fogged);
        }
    }
    // Fly-text: projected, rising, expiring.
    const HudCanvas cv = HudCanvas::make(1024, 768);
    WorldHudContext ctx;
    ctx.canvas = &cv;
    ctx.view = top_view(1024, 768);
    FlyTextList ft;
    FlyText a;
    a.anchor = {0, 0, 0};
    a.text = U"+100";
    ft.add(a);
    HudDrawList dl;
    wh.build(ctx, {}, types, atlas, fonts, dl, nullptr, &ft);
    CHECK(wh.stats().flytexts == 1 && !dl.items(1, HudList::Text).empty());
    const float y0 = dl.items(1, HudList::Text)[0].max.y;
    ft.update(1.0f);
    HudDrawList dl7;
    wh.build(ctx, {}, types, atlas, fonts, dl7, nullptr, &ft);
    CHECK(!dl7.items(1, HudList::Text).empty() && dl7.items(1, HudList::Text)[0].max.y > y0 + 15.0f);
    ft.update(1.5f);
    CHECK(ft.items().empty());
}

// #1121 (0x2ddac0 / 0x31de70 / 0x351a90 / 0x2e7fd0 [H]): the overhead record's bars.
//   - the overlay is the one of level ceil(10 x fraction), also with Smooth_Bar (cropped to the fraction): 0.55 -> 6;
//   - a unit with a model box: the record on the box anchor (box centre + camera-up x the box's extent along camera-up x
//     GUI_Bounds_Scale; the half-diagonal when GUI_Bounds_Scale is not 1), the shield bar centred there and the health bar
//     the shield's height x Health_Bar_Spacing below it; the record is hidden when the anchor is off screen.
void test_record_bars_1121() {
    std::string xml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="st_health"><Type>Bar</Type><Max_Bar_Level>10</Max_Bar_Level><Smooth_Bar>True</Smooth_Bar>
    <Bar_Texture_Name>i_bar_control_wide.tga</Bar_Texture_Name><Bar_Overlay_Name>)";
    for (int i = 0; i <= 10; ++i) xml += "i_bar_health_small" + std::to_string(i) + ".tga ";
    xml += R"(</Bar_Overlay_Name></CommandBarComponent>
  <CommandBarComponent Name="st_shields"><Type>Bar</Type><Max_Bar_Level>10</Max_Bar_Level><Smooth_Bar>True</Smooth_Bar>
    <Bar_Texture_Name>i_bar_control_wide.tga</Bar_Texture_Name><Bar_Overlay_Name>i_bar_shield_small10.tga</Bar_Overlay_Name></CommandBarComponent>
</CommandBarComponents>
)";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "bars1121.xml");
    CHECK(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    atlas.add({"i_bar_control_wide.tga", 0, 0, 34, 6, true});
    for (uint32_t i = 0; i <= 10; ++i) atlas.add({"i_bar_health_small" + std::to_string(i) + ".tga", 40, 8 * i, 34, 6, true});
    atlas.add({"i_bar_shield_small10.tga", 80, 0, 34, 6, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    std::vector<HudTypeInfo> types(1);
    types[0].gui_bracket_size = 0;
    WorldHud wh;
    wh.bind(t);
    const HudCanvas cv = HudCanvas::make(1024, 768);
    WorldHudContext ctx;
    ctx.canvas = &cv;
    ctx.view = top_view(1024, 768);
    HudUnit u;
    u.id = 7;
    u.owner = 0;
    u.position = {100, 50, 0};
    u.radius = 20.0f;
    u.selected = true;
    const auto quads = [&](const HudUnit& x) {
        HudDrawList dl;
        wh.build(ctx, std::span<const HudUnit>(&x, 1), types, atlas, fonts, dl, nullptr);
        const auto items = dl.items(0, HudList::Alpha);
        return std::vector<HudQuad>(items.begin(), items.end());
    };
    // the health fill: the quad on the overlay column (atlas x 40); its row gives the level
    const auto health_fill = [](const std::vector<HudQuad>& qs) -> const HudQuad* {
        for (const HudQuad& q : qs)
            if (std::fabs(q.uv0.x - 40.0f / 256.0f) < 1e-4f) return &q;
        return nullptr;
    };
    for (const auto& [hp, level] : {std::pair{1.0f, 10u}, std::pair{0.55f, 6u}, std::pair{0.25f, 3u}, std::pair{0.05f, 1u}}) {
        u.health = hp;
        const std::vector<HudQuad> qs = quads(u);
        const HudQuad* f = health_fill(qs);
        CHECK(f && std::fabs(f->uv0.y - 8.0f * static_cast<float>(level) / 256.0f) < 1e-4f);
        CHECK(f && near(f->max.x - f->min.x, 34.0f * hp, 1e-2f));  // Smooth_Bar crops it
    }
    // The box anchor.
    u.health = 0.5f;
    u.shield = 1.0f;
    u.has_box = true;
    u.box_center = {110, 40, 5};
    u.box_axes[0] = {30, 0, 0};
    u.box_axes[1] = {0, 10, 0};
    u.box_axes[2] = {0, 0, 5};
    const auto expect_anchor = [&](float lift) {
        float ax = 0, ay = 0;
        CHECK(project(ctx.view, u.box_center + ctx.view.up * lift, ax, ay));
        return Vec2f{ax, ay};
    };
    const float up_extent = std::fabs(ctx.view.up.x) * 30.0f + std::fabs(ctx.view.up.y) * 10.0f + std::fabs(ctx.view.up.z) * 5.0f;
    for (const float gbs : {1.0f, 2.0f}) {
        types[0].bounds_scale = gbs;
        const float lift = (gbs == 1.0f ? up_extent : std::sqrt(30.0f * 30.0f + 10.0f * 10.0f + 5.0f * 5.0f)) * gbs;
        const Vec2f a_px = expect_anchor(lift);
        UnitScreenBounds ab;
        CHECK(record_anchor(ctx.view, u, types[0], ab) && ab.visible && near(ab.cx, a_px.x, 1e-3f) && near(ab.cy, a_px.y, 1e-3f));
        const std::vector<HudQuad> qs = quads(u);
        CHECK(wh.stats().box_records == 1 && wh.stats().bars == 2 && wh.stats().brackets == 1);
        const HudQuad* shield = nullptr;
        for (const HudQuad& q : qs)
            if (std::fabs(q.uv0.x - 80.0f / 256.0f) < 1e-4f) shield = &q;
        const HudQuad* health = health_fill(qs);
        const Vec2f a = cv.pixel_to_canvas(a_px.x, a_px.y);
        CHECK(shield && near(0.5f * (shield->min.y + shield->max.y), a.y, 1e-2f));
        // the health bar's centre: the shield's height (6 units) x Health_Bar_Spacing (2) below, canvas +Y up
        const Vec2f below = cv.pixel_to_canvas(a_px.x, a_px.y + 2.0f * 6.0f / cv.units_per_pixel_y);
        CHECK(health && near(0.5f * (health->min.y + health->max.y), below.y, 1e-2f));
    }
    types[0].bounds_scale = 1.0f;
    u.shield = -1.0f;  // no shield: the health bar centred on the anchor
    {
        const std::vector<HudQuad> qs = quads(u);
        const HudQuad* health = health_fill(qs);
        const Vec2f a_px = expect_anchor(up_extent);
        CHECK(health && near(0.5f * (health->min.y + health->max.y), cv.pixel_to_canvas(a_px.x, a_px.y).y, 1e-2f));
    }
    u.box_center = {100, 50 + 100000.0f, 0};  // the anchor off screen: no record, the bracket stays
    quads(u);
    CHECK(wh.stats().box_records == 0 && wh.stats().bars == 0 && wh.stats().brackets == 1);
    u.has_box = false;  // no box: the bars stack above the bounding sphere as before
    quads(u);
    CHECK(wh.stats().box_records == 0 && wh.stats().bars == 1);
}

// #475 (TACTICAL_COMMANDBAR_COMPONENTS.md "Overhead status record" [H]): bribed_icon and st_garrison_icon right of the
// health bar for allied units, remote_bomb_icon right of that (past the bribed icon while it shows), and a row of
// garrison_slot_icon under the bar, lit (alternate texture) for the occupied slots, left to right.
void test_world_status_icons() {
    const char* xml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="st_health"><Type>Bar</Type><Max_Bar_Level>10</Max_Bar_Level><Smooth_Bar>True</Smooth_Bar>
    <Bar_Texture_Name>i_bar_control_wide.tga</Bar_Texture_Name><Bar_Overlay_Name>i_bar_health_small10.tga</Bar_Overlay_Name></CommandBarComponent>
  <CommandBarComponent Name="bribed_icon"><Type>Button</Type><Icon_Texture_Name>i_sa_tactical_bribe.tga</Icon_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="remote_bomb_icon"><Type>Button</Type><Icon_Texture_Name>i_icon_bomb.tga</Icon_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="st_garrison_icon"><Type>Button</Type><Icon_Texture_Name>i_garrison_flag.tga</Icon_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="garrison_slot_icon"><Type>Button</Type><Icon_Texture_Name>i_dialogue_radio_off.tga</Icon_Texture_Name>
    <Icon_Alternate_Texture_Name>i_dialogue_radio_on.tga</Icon_Alternate_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="surface_mod_icon"><Type>TextButton</Type><Icon_Texture_Name>i_sa_tactical_bribe.tga</Icon_Texture_Name></CommandBarComponent>
</CommandBarComponents>
)";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "status.xml");
    CHECK(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    atlas.add({"i_bar_control_wide.tga", 0, 0, 34, 6, true});
    atlas.add({"i_bar_health_small10.tga", 0, 8, 34, 6, true});
    atlas.add({"i_sa_tactical_bribe.tga", 40, 0, 10, 10, true});
    atlas.add({"i_icon_bomb.tga", 52, 0, 8, 8, true});
    atlas.add({"i_garrison_flag.tga", 62, 0, 12, 12, true});
    atlas.add({"i_dialogue_radio_off.tga", 76, 0, 6, 6, true});
    atlas.add({"i_dialogue_radio_on.tga", 84, 0, 7, 7, true});
    atlas.add({"i_surface_good.tga", 92, 0, 14, 14, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    std::vector<HudTypeInfo> types(1);
    types[0].gui_bracket_size = 0;
    WorldHud wh;
    wh.bind(t);
    const HudCanvas cv = HudCanvas::make(1024, 768);
    WorldHudContext ctx;
    ctx.canvas = &cv;
    ctx.view = top_view(1024, 768);
    HudUnit base;
    base.id = 7;
    base.owner = 0;
    base.position = {100, 50, 0};
    base.radius = 20.0f;
    base.health = 1.0f;
    base.selected = true;
    struct Q {
        float w, h, x, y;
    };
    auto run = [&](const HudUnit& u) {
        HudDrawList dl;
        wh.build(ctx, std::span<const HudUnit>(&u, 1), types, atlas, fonts, dl, nullptr);
        std::vector<Q> out;
        for (const HudQuad& q : dl.items(0, HudList::Alpha))
            out.push_back({q.max.x - q.min.x, q.max.y - q.min.y, 0.5f * (q.min.x + q.max.x), 0.5f * (q.min.y + q.max.y)});
        return out;
    };
    // Quads by atlas size (the icons are square; the bar frame and its fill are 34 x 6; the [port] bracket stand-ins 6 x 16).
    auto is = [](const Q& q, float w) { return std::fabs(q.w - w) < 1e-3f && std::fabs(q.h - (w == 34.0f ? 6.0f : w)) < 1e-3f; };
    auto find = [&](const std::vector<Q>& qs, float w) -> const Q* {
        for (const Q& q : qs)
            if (is(q, w)) return &q;
        return nullptr;
    };
    auto count = [&](const std::vector<Q>& qs, float w) {
        size_t n = 0;
        for (const Q& q : qs) n += is(q, w) ? 1u : 0u;
        return n;
    };
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    {  // nothing set: the bar only
        const std::vector<Q> qs = run(base);
        CHECK(wh.stats().status_icons == 0 && find(qs, 34.0f));
    }
    {  // allied, bribed, bomb, garrison flag: bribe and flag at bar right + half their width, bomb past the bribe icon
        HudUnit u = base;
        u.bribed = u.bomb = u.garrison_flag = true;
        const std::vector<Q> qs = run(u);
        const Q* bar = find(qs, 34.0f);
        const Q* bribe = find(qs, 10.0f);
        const Q* bomb = find(qs, 8.0f);
        const Q* flag = find(qs, 12.0f);
        CHECK(wh.stats().status_icons == 3 && bar && bribe && bomb && flag);
        if (bar && bribe && bomb && flag) {
            std::printf("  status icons: bar centre (%.1f, %.1f), bribe x %.1f, flag x %.1f, bomb x %.1f\n", bar->x, bar->y,
                        bribe->x, flag->x, bomb->x);
            CHECK(near(bribe->x, bar->x + 17.0f + 5.0f) && near(bribe->y, bar->y));
            CHECK(near(flag->x, bar->x + 17.0f + 6.0f) && near(flag->y, bar->y));
            CHECK(near(bomb->x, bar->x + 17.0f + 10.0f + 4.0f) && near(bomb->y, bar->y));
        }
        u.bribed = false;  // the bomb moves up to the bar's right edge
        const std::vector<Q> qs2 = run(u);
        const Q* bar2 = find(qs2, 34.0f);
        const Q* bomb2 = find(qs2, 8.0f);
        CHECK(bar2 && bomb2 && !find(qs2, 10.0f));
        if (bar2 && bomb2) CHECK(near(bomb2->x, bar2->x + 17.0f + 4.0f));
    }
    {  // #296 surface_mod_icon: HudUnit::surface_icon left of the bar, x - bar_w/2 - icon_w/2, any owner
        HudUnit u = base;
        u.owner = 1;
        u.surface_icon = "i_surface_good.tga";
        const std::vector<Q> qs = run(u);
        const Q* bar = find(qs, 34.0f);
        const Q* sf = find(qs, 14.0f);
        CHECK(wh.stats().status_icons == 1 && bar && sf);
        if (bar && sf) CHECK(near(sf->x, bar->x - 17.0f - 7.0f) && near(sf->y, bar->y));
        u.surface_icon = "i_missing.tga";  // not in the atlas: nothing
        (void)run(u);
        CHECK(wh.stats().status_icons == 0);
    }
    {  // hostile: bribed and garrison flag are allied-only, the bomb still shows
        HudUnit u = base;
        u.owner = 1;
        u.bribed = u.bomb = u.garrison_flag = true;
        const std::vector<Q> qs = run(u);
        CHECK(wh.stats().status_icons == 1 && find(qs, 8.0f) && !find(qs, 10.0f) && !find(qs, 12.0f));
    }
    {  // #536: with the host's diplomacy predicate, an allied player's unit (owner 2, not the local player) is allied - the
       // allied-only icons show and its bracket keeps the own colour; an enemy's (owner 1) is tinted red.
        WorldHudContext dctx = ctx;
        dctx.hostile = [](int32_t owner) { return owner == 1; };
        auto red_bracket = [&](int32_t owner, uint32_t& icons) {
            HudUnit u = base;
            u.owner = owner;
            u.bribed = u.garrison_flag = true;
            HudDrawList dl;
            wh.build(dctx, std::span<const HudUnit>(&u, 1), types, atlas, fonts, dl, nullptr);
            icons = wh.stats().status_icons;
            bool red = false;
            for (const HudQuad& q : dl.items(0, HudList::Alpha))
                red = red || (q.color.r == 255 && q.color.g == 64 && q.color.b == 64);
            return red;
        };
        uint32_t ally_icons = 0, enemy_icons = 0;
        const bool ally_red = red_bracket(2, ally_icons), enemy_red = red_bracket(1, enemy_icons);
        std::printf("  #536 diplomacy: ally owner 2 -> %u status icons, red bracket %d; enemy owner 1 -> %u, red %d\n", ally_icons,
                    ally_red ? 1 : 0, enemy_icons, enemy_red ? 1 : 0);
        CHECK(ally_icons == 2 && !ally_red && enemy_icons == 0 && enemy_red);
    }
    {  // 3 slots, 1 occupied: radio_on, then two radio_off, one radio_off width (6) apart, centred under the bar
        HudUnit u = base;
        u.garrison_slots = 3;
        u.garrison_used = 1;
        const std::vector<Q> qs = run(u);
        const Q* bar = find(qs, 34.0f);
        const Q* on = find(qs, 7.0f);
        std::vector<float> offs;
        for (const Q& q : qs)
            if (is(q, 6.0f)) offs.push_back(q.x);
        CHECK(wh.stats().status_icons == 3 && bar && on && count(qs, 7.0f) == 1 && offs.size() == 2);
        if (bar && on && offs.size() == 2) {
            std::printf("  garrison slots 3 / 1: on x %.1f, off x %.1f %.1f (bar x %.1f)\n", on->x, offs[0], offs[1], bar->x);
            CHECK(near(on->x, bar->x - 6.0f) && near(offs[0], bar->x) && near(offs[1], bar->x + 6.0f));
            CHECK(near(on->y, bar->y - 3.0f - 3.5f) && near(qs.back().y, bar->y - 3.0f - 3.0f));
        }
        u.garrison_used = 3;  // full: all lit
        const std::vector<Q> qs2 = run(u);
        CHECK(count(qs2, 7.0f) == 3 && count(qs2, 6.0f) == 0);
    }
    {  // a hostile stealthed unit has no health bar, so no status icons
        HudUnit u = base;
        u.owner = 1;
        u.stealthed = true;
        u.bomb = true;
        u.garrison_slots = 2;
        (void)run(u);
        CHECK(wh.stats().status_icons == 0 && wh.stats().bars == 0);
    }
}

// #476 (TACTICAL_COMMANDBAR_COMPONENTS.md st_ability_icon, 0x2e7fd0 / 0x31de70 [H]): an allied unit's active ability icons
// (HudUnit::ability_icon, the second as a layer over the first) centred 3 px above its bars; none for a hostile unit.
void test_world_ability_icons() {
    const char* xml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="st_health"><Type>Bar</Type><Max_Bar_Level>10</Max_Bar_Level><Smooth_Bar>True</Smooth_Bar>
    <Bar_Texture_Name>i_bar_control_wide.tga</Bar_Texture_Name><Bar_Overlay_Name>i_bar_health_small10.tga</Bar_Overlay_Name></CommandBarComponent>
  <CommandBarComponent Name="st_shields"><Type>Bar</Type><Max_Bar_Level>10</Max_Bar_Level><Smooth_Bar>True</Smooth_Bar>
    <Bar_Texture_Name>i_bar_shield_frame.tga</Bar_Texture_Name><Bar_Overlay_Name>i_bar_shield_fill.tga</Bar_Overlay_Name></CommandBarComponent>
  <CommandBarComponent Name="st_ability_icon"><Type>Button</Type><Base_Layer>3</Base_Layer><Icon_Texture_Name>i_button_sa_blank.tga</Icon_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="lt_weather_icon"><Type>Icon</Type><Base_Layer>4</Base_Layer></CommandBarComponent>
</CommandBarComponents>
)";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "ability_icon.xml");
    CHECK(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    atlas.add({"i_bar_control_wide.tga", 0, 0, 34, 6, true});
    atlas.add({"i_bar_health_small10.tga", 0, 8, 34, 6, true});
    atlas.add({"i_bar_shield_frame.tga", 0, 16, 30, 4, true});
    atlas.add({"i_bar_shield_fill.tga", 0, 22, 30, 4, true});
    atlas.add({"i_sa_defend_mode.tga", 40, 0, 16, 16, true});
    atlas.add({"i_sa_sprint.tga", 60, 0, 14, 14, true});
    atlas.add({"i_pa_weather_rain.tga", 80, 0, 12, 12, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    std::vector<HudTypeInfo> types(1);
    types[0].gui_bracket_size = 0;
    WorldHud wh;
    wh.bind(t);
    const HudCanvas cv = HudCanvas::make(1024, 768);
    WorldHudContext ctx;
    ctx.canvas = &cv;
    ctx.view = top_view(1024, 768);
    HudUnit base;
    base.id = 7;
    base.owner = 0;
    base.position = {100, 50, 0};
    base.radius = 20.0f;
    base.selected = true;
    struct Q {
        float w, h, x, y;
        uint32_t layer;
        size_t order;
    };
    auto run = [&](const HudUnit& u) {
        HudDrawList dl;
        wh.build(ctx, std::span<const HudUnit>(&u, 1), types, atlas, fonts, dl, nullptr);
        std::vector<Q> out;
        for (uint32_t layer = 0; layer < 8; ++layer)
            for (const HudQuad& q : dl.items(layer, HudList::Alpha))
                out.push_back({q.max.x - q.min.x, q.max.y - q.min.y, 0.5f * (q.min.x + q.max.x), 0.5f * (q.min.y + q.max.y),
                               layer, out.size()});
        return out;
    };
    auto find = [](const std::vector<Q>& qs, float w, float h) -> const Q* {
        for (const Q& q : qs)
            if (std::fabs(q.w - w) < 1e-3f && std::fabs(q.h - h) < 1e-3f) return &q;
        return nullptr;
    };
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    {  // none set: no icon (the component's own blank texture is not drawn)
        (void)run(base);
        CHECK(wh.stats().ability_icons == 0 && wh.stats().bars == 1);
    }
    {  // one active ability, health bar only: centred on the bar, 3 px + half the icon above its top edge
        HudUnit u = base;
        u.ability_icon[0] = "i_sa_defend_mode.tga";
        const std::vector<Q> qs = run(u);
        const Q* bar = find(qs, 34.0f, 6.0f);
        const Q* ic = find(qs, 16.0f, 16.0f);
        CHECK(wh.stats().ability_icons == 1 && bar && ic);
        if (bar && ic) {
            std::printf("  ability icon: bar centre (%.1f, %.1f), icon centre (%.1f, %.1f), layer %u\n", bar->x, bar->y, ic->x,
                        ic->y, ic->layer);
            CHECK(near(ic->x, bar->x) && near(ic->y, bar->y + 3.0f + 3.0f + 8.0f) && ic->layer == 3);
        }
    }
    {  // two, over a shield bar: one button above the stack's top, the second layer at the first's centre, drawn after it
        HudUnit u = base;
        u.shield = 0.5f;
        u.ability_icon[0] = "i_sa_defend_mode.tga";
        u.ability_icon[1] = "i_sa_sprint.tga";
        const std::vector<Q> qs = run(u);
        const Q* bar = find(qs, 34.0f, 6.0f);
        const Q* first = find(qs, 16.0f, 16.0f);
        const Q* second = find(qs, 14.0f, 14.0f);
        CHECK(wh.stats().ability_icons == 2 && wh.stats().bars == 2 && bar && first && second);
        if (bar && first && second) {
            // health top = bar y + 3; then Health_Bar_Spacing 2 and the 4-high shield bar; then 3 px and half the icon
            const float top = bar->y + 3.0f + 2.0f + 4.0f;
            CHECK(near(first->x, bar->x) && near(first->y, top + 3.0f + 8.0f));
            CHECK(near(second->x, bar->x) && near(second->y, first->y) && second->order > first->order);
        }
    }
    {  // only the second slot active: it takes the first layer (retail: slot 1 -> the icon when slot 0 had none)
        HudUnit u = base;
        u.ability_icon[1] = "i_sa_sprint.tga";
        const std::vector<Q> qs = run(u);
        CHECK(wh.stats().ability_icons == 1 && find(qs, 14.0f, 14.0f));
    }
    {  // hostile: no ability icon
        HudUnit u = base;
        u.owner = 1;
        u.ability_icon[0] = "i_sa_defend_mode.tga";
        const std::vector<Q> qs = run(u);
        CHECK(wh.stats().ability_icons == 0 && !find(qs, 16.0f, 16.0f));
    }
    // #296 lt_weather_icon (TACTICAL_COMMANDBAR_COMPONENTS.md "lt_weather_icon", 0x31de70 [H]): the texture name from the
    // thresholds, then the icon 3 px + half its height above the bar on its own Base_Layer, any owner; beside an ability
    // icon both move apart by (12 / 2 + 16 / 2) / 2 = 7.
    CHECK(weather_status_icon("i_encyclopedia_weather_rain.tga", 0.3f, 1.0f, 0.4f, 0.5f) == "i_pa_weather_rain.tga");
    CHECK(weather_status_icon("i_encyclopedia_weather_rain.tga", 1.0f, 0.45f, 0.4f, 0.5f) == "i_pa_weather_rain.tga");
    CHECK(weather_status_icon("i_encyclopedia_weather_rain.tga", 0.4f, 0.5f, 0.4f, 0.5f).empty());  // not below either
    CHECK(weather_status_icon("", 0.1f, 0.1f, 0.4f, 0.5f).empty());                                 // no weather
    {  // a hostile unit with the weather icon alone: centred above the bar
        HudUnit u = base;
        u.owner = 1;
        u.weather_icon = "i_pa_weather_rain.tga";
        const std::vector<Q> qs = run(u);
        const Q* bar = find(qs, 34.0f, 6.0f);
        const Q* ic = find(qs, 12.0f, 12.0f);
        CHECK(wh.stats().weather_icons == 1 && bar && ic);
        if (bar && ic) CHECK(near(ic->x, bar->x) && near(ic->y, bar->y + 3.0f + 3.0f + 6.0f) && ic->layer == 4);
    }
    {  // with an ability icon: the ability icon 7 left of the bar's centre, the weather icon 7 right
        HudUnit u = base;
        u.weather_icon = "i_pa_weather_rain.tga";
        u.ability_icon[0] = "i_sa_defend_mode.tga";
        const std::vector<Q> qs = run(u);
        const Q* bar = find(qs, 34.0f, 6.0f);
        const Q* ab = find(qs, 16.0f, 16.0f);
        const Q* ic = find(qs, 12.0f, 12.0f);
        CHECK(wh.stats().weather_icons == 1 && wh.stats().ability_icons == 1 && bar && ab && ic);
        if (bar && ab && ic) {
            std::printf("  weather icon: bar x %.1f, ability x %.1f, weather x %.1f\n", bar->x, ab->x, ic->x);
            CHECK(near(ab->x, bar->x - 7.0f) && near(ic->x, bar->x + 7.0f) && near(ab->y, bar->y + 3.0f + 3.0f + 8.0f));
        }
    }
}

void test_routing() {
    InputRouter router;
    RoutedInput out;
    RouteHooks hooks;
    hooks.hud_hit = [](int32_t x, int32_t y) { return (x >= 100 && x < 200 && y >= 500) ? 42 : -1; };
    InputFrame f;
    f.width = 1024;
    f.height = 768;
    InputState world;
    // 1. Left click on the HUD: HUD press / release / click; the world never sees the button.
    f.mouse_x = 150;
    f.mouse_y = 600;
    f.buttons_down = button_bit(Button::Left);
    f.buttons_pressed = button_bit(Button::Left);
    router.route(f, hooks, out);
    world.update(out.world);
    CHECK(out.hud.size() == 1 && out.hud[0].kind == HudPointerEvent::Kind::Press && out.hud[0].component == 42);
    CHECK(out.world.buttons_down == 0 && out.owner[0] == PointerTarget::Hud && out.hover_component == 42);
    f.buttons_down = 0;
    f.buttons_pressed = 0;
    f.buttons_released = button_bit(Button::Left);
    router.route(f, hooks, out);
    world.update(out.world);
    CHECK(out.hud.size() == 2 && out.hud[1].kind == HudPointerEvent::Kind::Click && out.world.buttons_released == 0);
    CHECK(!world.button(Button::Left).click && !world.button(Button::Left).released);
    // 2. World drag-select ending over the HUD: the world gets press, hold and release (drag ends there).
    f.mouse_x = 600;
    f.mouse_y = 200;
    f.buttons_released = 0;
    f.buttons_down = f.buttons_pressed = button_bit(Button::Left);
    router.route(f, hooks, out);
    world.update(out.world);
    CHECK(out.hud.empty() && world.button(Button::Left).pressed && out.owner[0] == PointerTarget::World);
    f.buttons_pressed = 0;
    f.mouse_x = 150;
    f.mouse_y = 600;
    router.route(f, hooks, out);
    world.update(out.world);
    CHECK(world.button(Button::Left).down && world.button(Button::Left).dragging);
    f.buttons_down = 0;
    f.buttons_released = button_bit(Button::Left);
    router.route(f, hooks, out);
    world.update(out.world);
    CHECK(world.button(Button::Left).drag_ended && out.world.buttons_released == button_bit(Button::Left));
    CHECK(out.hud.size() == 1 && out.hud[0].kind == HudPointerEvent::Kind::Release);  // heard, no click
    // 3. Right press over the HUD then release over the world: HUD owns it, no click, world untouched.
    f.buttons_released = 0;
    f.buttons_down = f.buttons_pressed = button_bit(Button::Right);
    router.route(f, hooks, out);
    f.buttons_pressed = 0;
    f.buttons_down = 0;
    f.buttons_released = button_bit(Button::Right);
    f.mouse_x = 600;
    f.mouse_y = 100;
    router.route(f, hooks, out);
    CHECK(out.hud.size() == 1 && out.hud[0].kind == HudPointerEvent::Kind::Release && out.world.buttons_released == 0);
    // 4. Middle press over the HUD goes to the world (HUD takes no middle presses).
    f.mouse_x = 150;
    f.mouse_y = 600;
    f.buttons_released = 0;
    f.buttons_down = f.buttons_pressed = button_bit(Button::Middle);
    router.route(f, hooks, out);
    CHECK(out.world.buttons_pressed == button_bit(Button::Middle) && out.owner[2] == PointerTarget::World);
    f.buttons_down = 0;
    f.buttons_pressed = 0;
    f.buttons_released = button_bit(Button::Middle);
    router.route(f, hooks, out);
    // 5. Order: dialogs before HUD; overlay before everything; targeting blocks hover.
    bool dialog = true;
    hooks.dialog_hit = [&](int32_t, int32_t) { return dialog; };
    f.buttons_released = 0;
    f.buttons_down = f.buttons_pressed = button_bit(Button::Left);
    router.route(f, hooks, out);
    CHECK(out.owner[0] == PointerTarget::Dialog && out.hud.empty() && out.world.buttons_down == 0);
    f.buttons_down = f.buttons_pressed = 0;
    f.buttons_released = button_bit(Button::Left);
    router.route(f, hooks, out);
    CHECK(out.hud.empty() && out.world.buttons_released == 0);
    dialog = false;
    hooks.overlay_active = [] { return true; };
    f.buttons_released = 0;
    f.buttons_down = f.buttons_pressed = button_bit(Button::Left);
    router.route(f, hooks, out);
    CHECK(out.owner[0] == PointerTarget::Overlay && out.hover_component == -1 && out.world.buttons_down == 0);
    f.buttons_down = f.buttons_pressed = 0;
    f.buttons_released = button_bit(Button::Left);
    router.route(f, hooks, out);
    hooks.overlay_active = nullptr;
    hooks.targeting_active = [] { return true; };
    f.buttons_released = 0;
    router.route(f, hooks, out);
    CHECK(out.hover_component == -1);
    hooks.targeting_active = nullptr;
    // 6. Wheel and keys: world unless a dialog has focus.
    f.wheel = 1.0f;
    f.keys_down.set(vk::kLeft);
    router.route(f, hooks, out);
    CHECK(out.wheel_target == PointerTarget::World && out.world.wheel == 1.0f && out.keys_to_world && out.world.keys_down.test(vk::kLeft));
    hooks.dialog_focus = [] { return true; };
    router.route(f, hooks, out);
    CHECK(out.wheel_target == PointerTarget::Dialog && out.world.wheel == 0.0f && !out.keys_to_world &&
          !out.world.keys_down.test(vk::kLeft));
    // 7. A one-frame tap on the HUD (pressed + released in one frame): press, release, click.
    hooks.dialog_focus = nullptr;
    InputRouter r2;
    InputFrame tap = f;
    tap.wheel = 0;
    tap.mouse_x = 120;
    tap.mouse_y = 700;
    tap.buttons_down = 0;
    tap.buttons_pressed = tap.buttons_released = button_bit(Button::Left);
    r2.route(tap, hooks, out);
    CHECK(out.hud.size() == 3 && out.hud[2].kind == HudPointerEvent::Kind::Click && out.world.buttons_pressed == 0 &&
          r2.owner(Button::Left) == PointerTarget::None);
    // 8. #1525: a key pressed while a modal dialog has focus (e.g. Escape closing the pause menu) and still held on the
    // following frame after focus returns to the world must not synthesize a fresh key_pressed edge in InputState.
    {
        InputRouter r3;
        InputState st;
        bool dialog_open = true;
        RouteHooks h3;
        h3.dialog_focus = [&] { return dialog_open; };
        InputFrame k;
        k.keys_down.set(vk::kEscape);
        k.keys_pressed.set(vk::kEscape);
        r3.route(k, h3, out);
        st.update(out.world);
        CHECK(!out.keys_to_world && !st.key_pressed(vk::kEscape));
        dialog_open = false;  // dialog closed on that Escape press; key is still held on the next frame
        k.keys_pressed = {};
        r3.route(k, h3, out);
        st.update(out.world);
        CHECK(out.keys_to_world && !out.world.keys_down.test(vk::kEscape) && !st.key_pressed(vk::kEscape));
        // Release Escape, then press again: the new press reaches the world.
        k.keys_down = {};
        r3.route(k, h3, out);
        st.update(out.world);
        k.keys_down.set(vk::kEscape);
        k.keys_pressed.set(vk::kEscape);
        r3.route(k, h3, out);
        st.update(out.world);
        CHECK(st.key_pressed(vk::kEscape));
    }
    // 9. #1524: FORCE_CLICK_GUI events (forced = true) update HudButtons tab state without raising STORY_CLICK_GUI,
    // preventing feedback loops on TR's GCMenu (Reset_Era / Reset_Map). Player left clicks still emit STORY_CLICK_GUI.
    {
        ComponentTable tbl;
        const std::string xml =
            "<CommandBarComponents>"
            "<CommandBarComponent Name=\"era_01\"><Type>Button</Type><Tab>True</Tab><Group>Era_Select</Group></CommandBarComponent>"
            "<CommandBarComponent Name=\"Reset_Era\"><Type>Button</Type><Tab>True</Tab><Group>Era_Select</Group></CommandBarComponent>"
            "<CommandBarComponent Name=\"locked_btn\"><Type>Button</Type><Disabled>True</Disabled></CommandBarComponent>"
            "</CommandBarComponents>";
        const data::XmlDocument doc = data::XmlDocument::parse(xml);
        CHECK(doc.ok() && tbl.parse(doc.root()) == 3);
        HudButtons btns;
        btns.bind(tbl);
        const int32_t era01 = tbl.find("era_01"), reset = tbl.find("Reset_Era"), locked = tbl.find("locked_btn");
        CHECK(era01 >= 0 && reset >= 0 && locked >= 0);
        std::vector<HudPointerEvent> ev = {
            {HudPointerEvent::Kind::Click, Button::Left, era01, 0, 0, false},
            {HudPointerEvent::Kind::Click, Button::Right, era01, 0, 0, false},
            {HudPointerEvent::Kind::Click, Button::Left, locked, 0, 0, false},
            {HudPointerEvent::Kind::Click, Button::Left, reset, 0, 0, true},
        };
        std::vector<ButtonClick> clicks;
        btns.update(-1, ev, false, false, 1.0, clicks);
        CHECK(btns.visual(static_cast<uint32_t>(reset)) == ButtonVisual::Selected);
        CHECK(btns.visual(static_cast<uint32_t>(era01)) != ButtonVisual::Selected);
        std::vector<std::string_view> story_clicks;
        collect_story_gui_clicks(ev, tbl, btns, story_clicks);
        CHECK(story_clicks.size() == 1 && story_clicks[0] == "era_01");
    }
}

// #178 [port: Gabriel] A selected locked fleet group gets one ground outline: a selection circle in the local player's
// selection material, centred on the members and enclosing all of them. Unlocked, unselected or fleet groups off: none.
void test_tactical_hud_fleet_outline() {
    const ComponentTable t = hud_test::load_table();
    const TextureAtlas atlas = hud_test::make_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    std::vector<HudTypeInfo> types(1);
    types[0].select_box_scale = 10.0f;
    types[0].scale = 1.0f;
    std::vector<HudUnit> units(4);
    const float xs[4] = {0.0f, 100.0f, 0.0f, 900.0f};
    const float ys[4] = {0.0f, 0.0f, 100.0f, 900.0f};
    for (uint32_t i = 0; i < 4; ++i) {
        units[i].id = 20 + i;
        units[i].owner = 0;
        units[i].position = {xs[i], ys[i], 5.0f};
        units[i].selected = i == 0;  // one member selected: the group counts as selected
    }
    std::vector<HudFleetGroup> feed(1);
    feed[0].id = 4;
    feed[0].locked = true;
    feed[0].members = {20, 21, 22};
    TacticalHudFrame fr;
    fr.world.view = top_view(1024, 768);
    fr.world.selection_material = [](int32_t owner, bool land, bool hero, bool) {
        return std::string(land ? "land_" : "space_") + std::to_string(owner) + (hero ? "_hero" : "");
    };
    fr.fleet_groups = feed;
    const auto outlines = [&hud]() {
        std::vector<SelectionBlob> o;
        for (const SelectionBlob& b : hud.selection_blobs())
            if (b.radius > 50.0f) o.push_back(b);  // unit circles are 10
        return o;
    };
    hud.build(fr, units, types);
    CHECK(outlines().empty() && hud.stats().fleet_outlines == 0);  // fleet groups off
    fr.fleet_groups_on = true;
    hud.build(fr, units, types);
    const std::vector<SelectionBlob> o = outlines();
    CHECK(o.size() == 1 && hud.stats().fleet_outlines == 1);
    if (o.size() == 1) {
        // centroid (33.3, 33.3); the farthest member (100, 0) or (0, 100) is 74.5 away, plus its circle (10)
        CHECK(std::fabs(o[0].center.x - 100.0f / 3.0f) < 0.1f && std::fabs(o[0].center.y - 100.0f / 3.0f) < 0.1f);
        CHECK(o[0].radius >= 84.0f && o[0].radius < 110.0f && o[0].material == "space_0" && !o[0].land);
    }
    feed[0].locked = false;
    hud.build(fr, units, types);
    CHECK(outlines().empty());
    feed[0].locked = true;
    for (HudUnit& u : units) u.selected = u.id == 23;  // only the ungrouped unit
    hud.build(fr, units, types);
    CHECK(outlines().empty() && hud.stats().fleet_outlines == 0);

    // #179: a move being aimed with a locked group selected: a faint circle at each member's destination slot.
    const std::vector<HudFleetGoal> goals = {{20, 500.0f, 600.0f}, {21, 600.0f, 600.0f}, {22, 500.0f, 700.0f}};
    fr.fleet_preview = goals;
    hud.build(fr, units, types);
    std::vector<SelectionBlob> faint;
    for (const SelectionBlob& b : hud.selection_blobs())
        if (b.alpha < 1.0f) faint.push_back(b);
    CHECK(faint.size() == 3 && hud.stats().fleet_preview == 3);
    if (faint.size() == 3)
        CHECK(faint[1].center.x == 600.0f && faint[1].center.y == 600.0f && faint[1].center.z == 5.0f && faint[1].radius == 5.0f &&  // #1121: s / 2
              faint[1].material == "space_0" && faint[1].alpha > 0.0f);
    fr.fleet_groups_on = false;
    hud.build(fr, units, types);
    CHECK(hud.stats().fleet_preview == 0);
}

// #174 [port: Gabriel] Fleet groups in the selected-unit bar: each group's selected members by type, then the ungrouped
// units; a header tab per group run selects the whole group; past the last slot one "+N" entry holds the rest. Off, the
// bar is the retail one whatever the feed holds.
void test_tactical_hud_fleet_groups() {
    // The grouping by itself: units 10..15 (types 1 1 2 1 2 1), all selected; group 3 = {12, 13}, group 5 = {10, 14}.
    std::vector<HudUnit> units(6);
    const uint32_t type_of[6] = {1, 1, 2, 1, 2, 1};
    for (uint32_t i = 0; i < 6; ++i) {
        units[i].id = 10 + i;
        units[i].type = type_of[i];
        units[i].owner = 0;
        units[i].selected = true;
    }
    std::vector<HudFleetGroup> fleets(2);
    fleets[0].id = 3;
    fleets[0].members = {12, 13};
    fleets[1].id = 5;
    fleets[1].locked = true;
    fleets[1].members = {10, 14};
    {
        const std::vector<SelectedGroup> g = group_selection_fleets(units, fleets, 24);
        CHECK(g.size() == 5);
        if (g.size() == 5) {
            CHECK(g[0].fleet == 3 && g[0].type == 2 && g[0].ids == (std::vector<uint32_t>{12}));
            CHECK(g[1].fleet == 3 && g[1].type == 1 && g[1].ids == (std::vector<uint32_t>{13}));
            CHECK(g[2].fleet == 5 && g[2].type == 1 && g[2].ids == (std::vector<uint32_t>{10}));
            CHECK(g[3].fleet == 5 && g[3].type == 2 && g[3].ids == (std::vector<uint32_t>{14}));
            CHECK(g[4].fleet == 0 && g[4].type == 1 && g[4].ids == (std::vector<uint32_t>{11, 15}));
            for (const SelectedGroup& e : g) CHECK(!e.overflow);
        }
        // Four slots: the fourth holds every unit from the fourth entry on.
        const std::vector<SelectedGroup> o = group_selection_fleets(units, fleets, 4);
        CHECK(o.size() == 4 && o[3].overflow && o[3].fleet == 0 && o[3].ids == (std::vector<uint32_t>{11, 14, 15}));
        CHECK(o.size() == 4 && !o[2].overflow && o[2].ids == (std::vector<uint32_t>{10}));
    }

    // The HUD (the test table has two portrait slots).
    const ComponentTable t = hud_test::load_table();
    const TextureAtlas atlas = hud_test::make_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    std::vector<HudTypeInfo> types(3);
    for (HudUnit& u : units) u.selected = u.id <= 12;  // 10, 11 (type 1), 12 (type 2)
    std::vector<HudFleetGroup> one(1);
    one[0].id = 7;
    one[0].name = U"Vanguard";
    one[0].locked = true;
    one[0].members = {10, 11, 15};  // 15 is not selected
    TacticalHudFrame fr;
    fr.world.view = top_view(1024, 768);
    hud.build(fr, units, types);
    const uint64_t retail = hud.draw_list().digest();
    const std::vector<SelectedGroup> retail_groups = hud.panel_groups();
    // Off: the feed changes nothing.
    fr.fleet_groups = one;
    hud.build(fr, units, types);
    CHECK(hud.draw_list().digest() == retail && hud.stats().fleet_tabs == 0);
    CHECK(hud.panel_groups().size() == retail_groups.size());
    // On: group 7's run {10, 11} with a tab, then the ungrouped 12.
    fr.fleet_groups_on = true;
    hud.build(fr, units, types);
    const auto& g = hud.panel_groups();
    CHECK(g.size() == 2 && g[0].fleet == 7 && g[0].ids == (std::vector<uint32_t>{10, 11}) && g[1].fleet == 0 &&
          g[1].ids == (std::vector<uint32_t>{12}));
    CHECK(hud.stats().fleet_tabs == 1 && hud.draw_list().digest() != retail);
    const HudHitBox* tab = nullptr;
    for (const HudHitBox& b : hud.hit_boxes())
        if (b.component == kFleetTabHitBase) tab = &b;
    CHECK(tab != nullptr);
    if (tab) {
        const Vec2f c{0.5f * (tab->min.x + tab->max.x), 0.5f * (tab->min.y + tab->max.y)};
        const Vec2f px = hud.canvas().canvas_to_pixel(c.x, c.y);
        CHECK(hud.hit_test(static_cast<int32_t>(px.x), static_cast<int32_t>(px.y)) == kFleetTabHitBase);
    }
    // #177: a left click as the router delivers it (press, release, click), through update_input.
    const auto left_click = [&](int32_t component) {
        std::vector<commands::EventData> o;
        RoutedInput ri;
        ri.hover_component = component;
        ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, component, 0, 0},
                  {HudPointerEvent::Kind::Release, Button::Left, component, 0, 0},
                  {HudPointerEvent::Kind::Click, Button::Left, component, 0, 0}};
        hud.update_input(ri, false, false, 1.0, o, nullptr);
        return o;
    };
    // A tab click selects the whole group (15 included); a portrait click in the run selects its units of that type.
    std::vector<commands::EventData> cmds = left_click(kFleetTabHitBase);
    CHECK(cmds.size() == 1 && cmds[0] == commands::ev::select({10, 11, 15}));
    cmds = left_click(t.find("s_select_00"));
    CHECK(cmds.size() == 1 && cmds[0] == commands::ev::select({10, 11}));
    // Overflow with two slots: 12 (type 2) joins a second group, so three entries: the second slot is "+N".
    std::vector<HudFleetGroup> two = one;
    two.push_back(HudFleetGroup{8, U"", false, {12}});
    for (HudUnit& u : units) u.selected = u.id <= 13;  // 13 is ungrouped
    fr.fleet_groups = two;
    hud.build(fr, units, types);
    CHECK(hud.panel_groups().size() == 2 && hud.panel_groups()[1].overflow &&
          hud.panel_groups()[1].ids == (std::vector<uint32_t>{12, 13}));
    CHECK(hud.stats().fleet_tabs == 1);  // the overflow slot has no tab
    // #176: a right click on the tab asks the host to rename the group (value = its id, name = its name in UTF-8).
    std::vector<commands::EventData> out;
    std::vector<HudAction> acts;
    RoutedInput r;
    r.hover_component = kFleetTabHitBase;
    r.hud = {{HudPointerEvent::Kind::Press, Button::Right, kFleetTabHitBase, 0, 0},
             {HudPointerEvent::Kind::Release, Button::Right, kFleetTabHitBase, 0, 0},
             {HudPointerEvent::Kind::Click, Button::Right, kFleetTabHitBase, 0, 0}};
    hud.update_input(r, false, false, 1.0, out, &acts);
    CHECK(out.empty() && acts.size() == 1 && acts[0].kind() == HudAction::Kind::FleetGroupRename &&
          acts[0].as<hud_act::FleetGroupRename>()->group == 7 && acts[0].as<hud_act::FleetGroupRename>()->name == "Vanguard");

    // #177: Merge on the oldest tab when the selection spans two groups; Split on a tab whose group is partly selected.
    const auto has_box = [&](int32_t component) {
        for (const HudHitBox& hb : hud.hit_boxes())
            if (hb.component == component) return true;
        return false;
    };
    for (HudUnit& u : units) u.selected = u.id == 10 || u.id == 12;  // group 7 (10 of 10, 11, 15) and group 8 (12)
    hud.build(fr, units, types);
    CHECK(hud.stats().fleet_tabs == 2 && has_box(kFleetMergeHitBase) && !has_box(kFleetMergeHitBase + 1));
    CHECK(has_box(kFleetSplitHitBase) && !has_box(kFleetSplitHitBase + 1));  // group 7 partly selected; group 8 wholly
    commands::FleetGroupCommand merge, split;
    merge.op = commands::FleetGroupOp::Merge;
    split.op = commands::FleetGroupOp::Create;
    std::vector<commands::EventData> got = left_click(kFleetMergeHitBase);
    CHECK(got.size() == 1 && got[0] == commands::fleet_group_event(merge));
    got = left_click(kFleetSplitHitBase);
    CHECK(got.size() == 1 && got[0] == commands::fleet_group_event(split));
    // One group, wholly selected: neither button.
    for (HudUnit& u : units) u.selected = u.id == 12;
    hud.build(fr, units, types);
    CHECK(hud.stats().fleet_tabs == 1 && !has_box(kFleetMergeHitBase) && !has_box(kFleetSplitHitBase));
}

void test_tactical_hud() {
    const ComponentTable t = hud_test::load_table();
    const TextureAtlas atlas = hud_test::make_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    std::vector<HudTypeInfo> types(2);
    std::vector<HudUnit> units(4);
    for (uint32_t i = 0; i < 4; ++i) {
        units[i].id = 10 + i;
        units[i].type = i < 3 ? 1 : 0;
        units[i].owner = 0;
        units[i].position = {static_cast<float>(i) * 50.0f, 0, 0};
        units[i].selected = i != 2;
        units[i].health = 0.25f * static_cast<float>(i + 1);
    }
    uint64_t digest = 0;
    for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}, std::pair{1280u, 1024u}}) {
        hud.resize(w, h);
        TacticalHudFrame fr;
        fr.world.view = top_view(w, h);
        fr.credits = 1500;
        hud.build(fr, units, types);
        const auto& g = hud.panel_groups();
        CHECK(g.size() == 2 && g[0].type == 1 && g[0].ids == (std::vector<uint32_t>{10, 11}) && g[1].ids == (std::vector<uint32_t>{13}));
        CHECK(g.size() == 2 && g[0].cards == 2 && g[0].health < 0.0f && near(g[1].health, 1.0f));  // two slots: the pair is one "x2" card
        CHECK(hud.stats().panel_slots == 2 && hud.stats().world.brackets == 3 && hud.stats().radar_blips == 4);
        CHECK(hud.stats().radar_grid_lines == 50);  // #1021: the backdrop grid, 25 + 25 lines
        // Hit test at the first portrait -> s_select_00; a click there selects that group.
        const ComponentPlacement& p = hud.layout().placement(static_cast<uint32_t>(t.find("s_select_00")));
        CHECK(p.placed);
        const Vec2f px = hud.canvas().canvas_to_pixel(p.center.x, p.center.y);
        const int32_t hit = hud.hit_test(static_cast<int32_t>(px.x), static_cast<int32_t>(px.y));
        CHECK(hit == t.find("s_select_00"));
        CHECK(hud.hit_test(static_cast<int32_t>(w / 2), 10) == -1);
        // through update_input (the game's path): press, release, click as the router delivers them
        const auto click_at = [&](Button b) {
            std::vector<commands::EventData> o;
            RoutedInput ri;
            ri.hover_component = hit;
            ri.hud = {{HudPointerEvent::Kind::Press, b, hit, 0, 0}, {HudPointerEvent::Kind::Release, b, hit, 0, 0},
                      {HudPointerEvent::Kind::Click, b, hit, 0, 0}};
            hud.update_input(ri, false, false, 1.0, o, nullptr);
            return o;
        };
        std::vector<commands::EventData> cmds = click_at(Button::Left);
        CHECK(cmds.size() == 1 && cmds[0] == commands::ev::select({10, 11}));
        CHECK(click_at(Button::Right).empty());
        {  // the pointer leaves the HUD again (no hover look in the draw lists below)
            std::vector<commands::EventData> o;
            hud.update_input(RoutedInput{}, false, false, 1.0, o, nullptr);
        }
        // Determinism: the same inputs give the same draw list.
        const uint64_t d1 = hud.draw_list().digest();
        hud.build(fr, units, types);
        CHECK(hud.draw_list().digest() == d1);
        if (w == 1024) digest = d1;
        // q6 t19 (OBJECT_SCRIPTS §10.3): a Lua-hidden unit has no radar blip unless its type is
        // Visible_On_Radar_When_Fogged (own units too).
        units[3].script_hidden = true;
        hud.build(fr, units, types);
        CHECK(hud.stats().radar_blips == 3);
        types[0].visible_on_radar_when_fogged = true;
        hud.build(fr, units, types);
        CHECK(hud.stats().radar_blips == 4);
        types[0].visible_on_radar_when_fogged = false;
        units[3].script_hidden = false;
        // map1 t01 (radar filter 0x35b4d0): a fog-hidden unit has no blip unless Visible_On_Radar_When_Fogged; a
        // contained (garrisoned / transported) one has none either way.
        units[3].fog_hidden = true;
        hud.build(fr, units, types);
        CHECK(hud.stats().radar_blips == 3);
        // #1069 (0x35b4d0 tests the render object's hidden flag, 0x264cb0 [H]): a fogged object the renderer keeps drawn as
        // a fog ghost (Initial_State_ / Last_State_Visible_Under_FOW, e.g. the skirmish mining pads) keeps its blip [M].
        units[3].fog_ghost = true;
        hud.build(fr, units, types);
        CHECK(hud.stats().radar_blips == 4);
        units[3].fog_ghost = false;
        types[0].visible_on_radar_when_fogged = true;
        hud.build(fr, units, types);
        CHECK(hud.stats().radar_blips == 4);
        units[3].fog_hidden = false;
        units[3].contained = true;
        hud.build(fr, units, types);
        CHECK(hud.stats().radar_blips == 3);
        types[0].visible_on_radar_when_fogged = false;
        units[3].contained = false;
        {  // #1069 the space radar's look (0x2696f0 / 0x35b4d0 / 0x26b700 [H])
            const auto count = [&](Rgba8 c, bool turned) {
                size_t n = 0;
                for (uint32_t l = 0; l < kHudLayers; ++l)
                    for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha)) n += q.color == c && q.has_corners == turned;
                return n;
            };
            hud.build(fr, units, types);
            // the base fill: RADARMAP.XML's SPACE colour, opaque (no settings: FoC's 12, 30, 51, 255)
            CHECK(count(Rgba8{12, 30, 51, 255}, false) == 1);
            RadarSettings rs;
            rs.space_fill = {1, 2, 3, 255};
            fr.radar_settings = &rs;
            hud.build(fr, units, types);
            CHECK(count(Rgba8{1, 2, 3, 255}, false) == 1 && count(Rgba8{12, 30, 51, 255}, false) == 0);
            fr.radar_settings = nullptr;
            // a neutral owner's icon: the neutral faction's colour (unit 2 is the unselected one; selected ones keep the
            // selection colour)
            fr.radar_neutral = [](int32_t owner) { return owner == 0; };
            fr.radar_neutral_color = {100, 100, 100, 255};
            hud.build(fr, units, types);
            CHECK(count(Rgba8{100, 100, 100, 255}, false) == 1);
            units[2].background = true;  // In_Background: white, not the owner's colour
            hud.build(fr, units, types);
            CHECK(count(Rgba8{100, 100, 100, 255}, false) == 0);
            units[2].background = false;
            fr.radar_neutral = {};
            // the camera frame: solid white lines (at most 4, clipped to the radar), no dotted stand-in
            const uint32_t lines = hud.stats().radar_frame_lines;
            CHECK(lines >= 1 && lines <= 4 && count(Rgba8{255, 255, 255, 255}, true) == lines);
            CHECK(count(Rgba8{255, 255, 255, 200}, false) == 0);
        }
    }
    CHECK(digest != 0);
}

// OI 2026-10-28: planet panel texts, credits separator, Game Paused banner (Resume -> HudAction::ResumeGame) and the
// Mission Objectives box.
const char* kTacticalPanelsXml = R"(<CommandBarComponents>
  <CommandBarComponent Name="Text_Planet_tactical"><Type>TextButton</Type><Font_Name>Arial</Font_Name></CommandBarComponent>
  <CommandBarComponent Name="Text_Tactical_Tech"><Type>TextButton</Type><Font_Name>Arial</Font_Name></CommandBarComponent>
  <CommandBarComponent Name="Text_Planetary_Pop"><Type>TextButton</Type><Font_Name>Arial</Font_Name></CommandBarComponent>
  <CommandBarComponent Name="Text_Pop_Cap"><Type>TextButton</Type><Font_Name>Arial</Font_Name></CommandBarComponent>
  <CommandBarComponent Name="Movie_tactical"><Type>Icon</Type><Size>200 200</Size></CommandBarComponent>
  <CommandBarComponent Name="Text_Credits_tactical"><Type>TextButton</Type><Font_Name>Arial</Font_Name></CommandBarComponent>
  <CommandBarComponent Name="text_attack"><Type>TextButton</Type><Font_Name>Arial</Font_Name><Font_Point_Size>7</Font_Point_Size></CommandBarComponent>
  <CommandBarComponent Name="attack_button"><Type>TextButton</Type><Font_Name>Arial</Font_Name><Font_Point_Size>7</Font_Point_Size>
    <Text_Color>255 64 64 255</Text_Color></CommandBarComponent>
  <CommandBarComponent Name="pause_shell"><Model_Name>i_attack_mode.alo</Model_Name><Hidden>True</Hidden><Type>Shell</Type>
    <Model_Offset_X>False</Model_Offset_X><Model_Offset_Y>True</Model_Offset_Y><Manual_Offset>True</Manual_Offset>
    <Tutorial_Scene>True</Tutorial_Scene></CommandBarComponent>
  <CommandBarComponent Name="objective_back"><Type>TextButton</Type><Blank_Texture_Name>i_tooltip_back.tga</Blank_Texture_Name>
    <Base_Layer>3</Base_Layer><Size>266 14</Size><Offset>5 2</Offset></CommandBarComponent>
  <CommandBarComponent Name="objective_header_text"><Type>TextButton</Type><Font_Name>Arial</Font_Name><Font_Point_Size>8</Font_Point_Size>
    <Text_Color>255 255 255 255</Text_Color><Text_Color2>255 0 0 255</Text_Color2><Base_Layer>4</Base_Layer><Size>5 18</Size></CommandBarComponent>
  <CommandBarComponent Name="objective_text"><Type>TextButton</Type><Font_Name>Arial</Font_Name><Font_Point_Size>7</Font_Point_Size>
    <Text_Color>255 255 255 255</Text_Color><Text_Color2>128 128 128 255</Text_Color2><Base_Layer>4</Base_Layer><Size>40 16</Size></CommandBarComponent>
</CommandBarComponents>)";

void test_tactical_panels() {
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kTacticalPanelsXml), "tp.xml");
    t.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 64;
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TextDatabase text;
    text.add("TEXT_TECH", u"Tech:");
    text.add("TEXT_GAME_PAUSED", u"Game Paused");
    text.add("TEXT_BUTTON_RESUME_GAME", u"Resume Game");
    text.add("TEXT_TEST_OBJECTIVE_HEADER", u"Mission Objectives");
    text.add("TEXT_OBJ_1", u"Destroy all enemy space forces to win. Keep the space station alive until the end.");
    TacticalHud hud;
    hud.init(t, atlas, fonts, &text);
    hud.resize(1920, 1080);
    // Thousands separator.
    CHECK(hud_thousands(13000) == U"13,000" && hud_thousands(668) == U"668" && hud_thousands(-1250) == U"-1,250" &&
          hud_thousands(1234567) == U"1,234,567" && hud_thousands(0) == U"0");
    // #47 t08 (0x3e6dc0 [H]): the battle credits text is "$ " and the grouped whole credits, set each HUD frame (no tick).
    {  // #1021 radar_grid_quads: a 175 x 175 radar at (100, 50), 2 canvas units per pixel: 25 columns 7 units apart from the
       // left edge and 25 rows from the top edge, each one pixel (2 units) wide, white on the white page. #2247: a line is
       // one texel (7 / 32 units) of alpha 55, so a pixel of 2 units shows 55 x 0.109.
        const std::vector<HudQuad> g = radar_grid_quads({100.0f, 50.0f}, {175.0f, 175.0f}, 2.0f, 2.0f);
        CHECK(g.size() == 50);
        if (g.size() == 50) {
            CHECK(near(g[0].min.x, 12.5f) && near(g[0].max.x, 14.5f) && near(g[0].min.y, -37.5f) && near(g[0].max.y, 137.5f));
            CHECK(near(g[1].min.x, 19.5f) && near(g[24].min.x, 12.5f + 24.0f * 7.0f));
            CHECK(near(g[25].max.y, 137.5f) && near(g[25].min.y, 135.5f) && near(g[26].max.y, 130.5f) && near(g[49].min.x, 12.5f));
            CHECK(g[0].color == (Rgba8{255, 255, 255, 6}) && g[0].page == kHudPageWhite && g[49].color == g[0].color);
        }
        // a texel of two pixels keeps its width and the texture's alpha
        const std::vector<HudQuad> wide = radar_grid_quads({0.0f, 0.0f}, {1600.0f, 1600.0f}, 1.0f, 1.0f);
        CHECK(wide.size() == 50 && near(wide[0].max.x - wide[0].min.x, 2.0f) && wide[0].color == (Rgba8{255, 255, 255, 55}));
        CHECK(radar_grid_quads({0.0f, 0.0f}, {0.0f, 10.0f}, 1.0f, 1.0f).empty());
    }
    CHECK(hud_credits_text(13000) == U"$ 13,000" && hud_credits_text(0) == U"$ 0" && hud_credits_text(-1250) == U"$ -1,250");
    // #1039: "used/cap" whenever there is a cap, a 0 cap too (retail Kessel story mission "0/0", land skirmish "0/9").
    CHECK(hud_pop_text(0, 9) == U"0/9" && hud_pop_text(0, 0) == U"0/0" && hud_pop_text(4, 20) == U"4/20" && hud_pop_text(3, -1) == U"3");
    TacticalHudFrame fr;
    fr.credits = 13000;
    fr.planet_name = U"Nal Hutta";
    fr.tech = 3;
    fr.pop = 13;
    fr.pop_cap = 20;
    // #47 t08: the drawn credits text is "$ 13,000" (its glyph quads against no credits text and "$ 1").
    auto text_glyphs = [&] {
        size_t n = 0;
        for (uint32_t layer = 0; layer < 16; ++layer) n += hud.draw_list().items(layer, HudList::Text).size();
        return n;
    };
    fr.credits = -1;
    hud.build(fr, {}, {});
    const size_t no_credits = text_glyphs();
    fr.credits = 13000;
    hud.build(fr, {}, {});
    const size_t big = text_glyphs() - no_credits;
    fr.credits = 1;
    hud.build(fr, {}, {});
    const size_t one = text_glyphs() - no_credits;
    // "$ 13,000" : "$ 1" = 7 : 2 visible glyphs, whatever the quads per glyph (outline); "13,000" : "1" would be 6 : 1.
    CHECK(one > 0 && big * 2 == one * 7);
    fr.credits = 13000;
    hud.build(fr, {}, {});
    auto text_of = [&](const char* n) {
        const ButtonRuntime* r = hud.buttons().find_state(static_cast<uint32_t>(t.find(n)));
        return r ? r->text : std::u32string();
    };
    CHECK(text_of("Text_Planet_tactical") == U"Nal Hutta");
    // t45 (capture C2): the name's line is centred on the bone, not hung half a line below it.
    {
        const Vec2f bone = hud.layout().placement(static_cast<uint32_t>(t.find("Text_Planet_tactical"))).center;
        float top = -1e9f;
        for (uint32_t layer = 0; layer < 16; ++layer)
            for (const HudQuad& q : hud.draw_list().items(layer, HudList::Text))
                if (std::fabs(0.5f * (q.min.x + q.max.x) - bone.x) < 60.0f && std::fabs(q.max.y - bone.y) < 20.0f) top = std::max(top, q.max.y);
        CHECK(top > bone.y + 1.0f);
        // t47: a name wider than Max_Text_Width stays on one line centred on the bone, inside it.
        const float limit = 0.5f * t[static_cast<size_t>(t.find("Text_Planet_tactical"))].max_text_width;
        fr.planet_name = U"Nal Hutta Nal Hutta Nal Hutta Nal Hutta";
        hud.build(fr, {}, {});
        float low = 1e9f, left = 1e9f, right = -1e9f;
        for (uint32_t layer = 0; layer < 16; ++layer)
            for (const HudQuad& q : hud.draw_list().items(layer, HudList::Text))
                if (std::fabs(0.5f * (q.min.x + q.max.x) - bone.x) < 150.0f && std::fabs(0.5f * (q.min.y + q.max.y) - bone.y) < 30.0f) {
                    low = std::min(low, q.min.y);
                    left = std::min(left, q.min.x);
                    right = std::max(right, q.max.x);
                }
        CHECK(low > bone.y - 15.0f && (limit <= 0.0f || (left >= bone.x - limit - 2.0f && right <= bone.x + limit + 2.0f)));
        fr.planet_name = U"Nal Hutta";
        hud.build(fr, {}, {});
    }
    CHECK(text_of("Text_Tactical_Tech") == U"Tech: 3");
    CHECK(text_of("Text_Planetary_Pop") == U"13/20" && text_of("Text_Pop_Cap").empty());  // QA D7: the tactical shell's bone
    fr.pop_cap = -1;
    fr.tech = -1;
    fr.planet_name.clear();
    hud.build(fr, {}, {});
    CHECK(text_of("Text_Planetary_Pop") == U"13" && text_of("Text_Tactical_Tech").empty() && text_of("Text_Planet_tactical").empty());
    // FIXPASS_GALACTIC §4.2, capture C2: the advisor loop in Movie_tactical, 200 x 200 with the bone (50, 288 from the bottom
    // left) at its bottom-left corner, straight alpha; nothing without a loop. 1920 x 1080: pixels x 70..351, y 394..675.
    CHECK(!hud.stats().advisor_movie);
    {
        const size_t before = hud.draw_list().total();
        fr.advisor.page = 30;
        hud.build(fr, {}, {});
        CHECK(hud.stats().advisor_movie && hud.draw_list().total() == before + 1);
        bool found = false;
        for (uint32_t l = 0; l < kHudLayers; ++l)
            for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha))
                if (q.page == 30) {
                    found = std::fabs(q.max.x - q.min.x - 200.0f) < 1e-3f && std::fabs(q.max.y - q.min.y - 200.0f) < 1e-3f &&
                            std::fabs(q.min.x - (-0.5f * hud.canvas().width + 50.0f)) < 1e-3f &&
                            std::fabs(q.min.y - (-0.5f * hud.canvas().height + 288.0f)) < 1e-3f;
                }
        CHECK(found);
        fr.advisor.page = -1;
        hud.build(fr, {}, {});
        CHECK(!hud.stats().advisor_movie && hud.draw_list().total() == before);
    }
    CHECK(!hud.stats().pause_banner && hud.stats().objectives == 0);
    const int32_t resume = t.find("attack_button");
    auto resume_hit = [&]() {
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == resume) return true;
        return false;
    };
    CHECK(!resume_hit());

    // Game Paused banner: top centre, Resume button under the bar; a click emits ResumeGame (no command).
    fr.paused = true;
    hud.build(fr, {}, {});
    CHECK(hud.stats().pause_banner && resume_hit());
    for (const HudHitBox& h : hud.hit_boxes())
        if (h.component == resume)
            CHECK(h.min.y > 0.3f * hud.canvas().height && std::fabs(h.min.x + h.max.x) < 20.0f);
    auto click = [&](int32_t ci, std::vector<commands::EventData>& out, std::vector<HudAction>& acts) {
        RoutedInput r;
        r.hover_component = ci;
        r.hud = {{HudPointerEvent::Kind::Press, Button::Left, ci, 0, 0}, {HudPointerEvent::Kind::Release, Button::Left, ci, 0, 0},
                 {HudPointerEvent::Kind::Click, Button::Left, ci, 0, 0}};
        hud.update_input(r, false, false, 1.0, out, &acts);
    };
    std::vector<commands::EventData> cmds;
    std::vector<HudAction> acts;
    click(resume, cmds, acts);
    CHECK(cmds.empty() && acts.size() == 1 && acts[0].kind() == HudAction::Kind::ResumeGame && acts[0].component_name == "attack_button");
    fr.pause_banner = false;
    hud.build(fr, {}, {});
    CHECK(!hud.stats().pause_banner && !resume_hit());
    fr.pause_banner = true;
    fr.paused = false;
    hud.build(fr, {}, {});
    acts.clear();
    click(resume, cmds, acts);  // stale click after the unpause: nothing
    CHECK(acts.empty() && cmds.empty());
    CHECK(!hud.stats().pause_shell && !hud.pause_shell_shown() && hud.pause_shell() == t.find("pause_shell"));
    // #1037: with the pause_shell model's bones (i_attack_mode.alo: text_attack, attack_button) the shell draws the frame;
    // the texts and the Resume hit box sit on the bones (Tutorial_Scene: model y 92 on the top edge), no stand-in frames.
    {
        const auto ps = static_cast<uint32_t>(t.find("pause_shell"));
        hud.layout().set_shell_bones(ps, {{"text_attack", 0, 80, 0}, {"attack_button", 0, 46, 0, {84, 13}, {0, 0}}});
        const bool loaded = fr.shells_loaded;
        fr.shells_loaded = true;
        fr.paused = true;
        hud.build(fr, {}, {});
        CHECK(hud.pause_shell_shown() && hud.stats().pause_banner && hud.stats().pause_shell);
        const float top = 0.5f * hud.canvas().height;
        bool on_bone = false;
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == resume)
                on_bone = std::fabs(0.5f * (h.min.y + h.max.y) - (top - 46.0f)) < 0.5f && std::fabs(h.max.x - h.min.x - 168.0f) < 0.5f &&
                          std::fabs(0.5f * (h.min.x + h.max.x)) < 0.5f;
        CHECK(on_bone);
        size_t frames = 0;
        for (const HudQuad& q : hud.draw_list().items(11, HudList::Alpha)) frames += q.max.x - q.min.x > 100.0f ? 1 : 0;
        CHECK(frames == 0);  // the stand-in's metal / yellow / red frames are gone
        fr.paused = false;
        hud.build(fr, {}, {});
        CHECK(!hud.pause_shell_shown() && !hud.stats().pause_shell &&
              !hud.layout().placement(static_cast<uint32_t>(resume)).placed);
        fr.shells_loaded = loaded;
    }

    // Mission Objectives: bottom right, wrapped, numbered.
    std::vector<HudObjective> objs(2);
    objs[0].text_key = "TEXT_OBJ_1";
    objs[1].text = U"Protect the mining facility.";
    objs[1].state = HudObjective::State::Complete;
    fr.objectives = objs;
    hud.build(fr, {}, {});
    CHECK(hud.stats().objectives == 2 && hud.stats().objective_lines >= 3);
    const float right = 0.5f * hud.canvas().width - 24.0f;
    CHECK(hud.stats().objectives_max.x == right && hud.stats().objectives_min.x < right - 200.0f &&
          hud.stats().objectives_max.y > hud.stats().objectives_min.y);
    bool backing = false, rule = false, grey = false;
    for (const HudQuad& q : hud.draw_list().items(3, HudList::Alpha))
        backing = backing || (std::fabs(q.max.x - right) < 0.01f && q.min.y < -0.4f * hud.canvas().height && q.max.x - q.min.x > 200.0f);
    for (const HudQuad& q : hud.draw_list().items(4, HudList::Alpha))
        rule = rule || (q.max.y - q.min.y < 1.5f && q.max.x - q.min.x > 200.0f);
    float min_x = 1e9f, max_x = -1e9f;
    for (const HudQuad& q : hud.draw_list().items(4, HudList::Text)) {
        grey = grey || q.color == Rgba8{128, 128, 128, 255};
        min_x = std::min(min_x, q.min.x);
        max_x = std::max(max_x, q.max.x);
    }
    CHECK(backing && rule && grey);
    CHECK(min_x > right - 266.0f && max_x <= right + 0.5f);  // all glyphs inside the box
    // #691 a battle-info line (Add_Objective(text, true)): a TEXT_TEST_BATTLE_INFO_HEADER section of its own above the
    // objectives (a second header rule above the objectives' one, which stays put: the box keeps its bottom and grows up).
    const auto rules = [&] {
        std::vector<float> ys;
        for (const HudQuad& q : hud.draw_list().items(4, HudList::Alpha))
            if (q.max.y - q.min.y < 1.5f && q.max.x - q.min.x > 200.0f) ys.push_back(q.max.y);
        return ys;
    };
    const auto box_top = [&] {
        float t = -1e9f;
        for (const HudQuad& q : hud.draw_list().items(3, HudList::Alpha))
            if (std::fabs(q.max.x - right) < 0.01f && q.max.x - q.min.x > 200.0f) t = std::max(t, q.max.y);
        return t;
    };
    const std::vector<float> rule1 = rules();
    const float top1 = box_top();
    CHECK(rule1.size() == 1 && hud.stats().battle_info == 0);
    objs.insert(objs.begin(), HudObjective{"", U"Space station bonus: +20% shields", HudObjective::State::Active, true});
    fr.objectives = objs;
    hud.build(fr, {}, {});
    const std::vector<float> rule2 = rules();
    CHECK(hud.stats().objectives == 3 && hud.stats().battle_info == 1 && rule2.size() == 2);
    CHECK(rule2.size() == 2 && rule2[0] > rule2[1] && std::fabs(rule2[1] - rule1[0]) < 0.01f && box_top() > top1 + 10.0f);
}

// #597 (Classic, a port line): the fleet cohesion line sits clear of the planet panel's name, tech and population texts
// at every resolution (100 % UI scale, fallback layout with the tech / population texts at the retail
// i_tactical_controls.alo bones), keeps its whole text, is squeezed no narrower than kCohesionMinWidthScale of its
// natural width, and adds nothing without a cohesion text. The planet panel components mirror the retail data
// (Text_Planet_tactical: EmpireAtWar-Bold 10, Max_Text_Width 110; Text_Tactical_Tech: Arial Bold 8; Text_Planetary_Pop:
// Arial Bold 6, right-justified, Text_Offset -10 0).
const char* kCohesionPanelXml = R"(<CommandBarComponents>
  <CommandBarComponent Name="Text_Planet_tactical"><Type>TextButton</Type><Font_Name>EmpireAtWar-Bold</Font_Name>
    <Font_Point_Size>10</Font_Point_Size><Max_Text_Width>110</Max_Text_Width><Text_Color>255 255 255 255</Text_Color></CommandBarComponent>
  <CommandBarComponent Name="Text_Tactical_Tech"><Type>TextButton</Type><Font_Name>Arial Bold</Font_Name>
    <Font_Point_Size>8</Font_Point_Size></CommandBarComponent>
  <CommandBarComponent Name="Text_Planetary_Pop"><Type>TextButton</Type><Font_Name>Arial Bold</Font_Name>
    <Font_Point_Size>6</Font_Point_Size><Right_Justified>True</Right_Justified><Text_Offset>-10 0</Text_Offset></CommandBarComponent>
</CommandBarComponents>)";

void test_tactical_cohesion_line() {
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kCohesionPanelXml), "cohesion.xml");
    t.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 64;
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TextDatabase text;
    text.add("TEXT_TECH", u"Tech:");
    TacticalHud hud;
    hud.init(t, atlas, fonts, &text);
    TacticalHudFrame fr;
    fr.planet_name = U"Kuat";
    fr.tech = 3;
    fr.pop = 13;
    fr.pop_cap = 20;
    const CommandBarComponent& name_c = t[static_cast<size_t>(t.find("Text_Planet_tactical"))];
    for (const char* cohesion : {"Fleet cohesion: Loose (O)", "Fleet cohesion: Tight (O)"})
        for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1280u, 1024u}, std::pair{1920u, 1080u}, std::pair{2000u, 1125u},
                            std::pair{2560u, 1440u}, std::pair{3840u, 2160u}}) {
            hud.resize(w, h);
            const float hw = 0.5f * hud.canvas().width, hh = 0.5f * hud.canvas().height;
            // i_tactical_controls.alo: Text_Tactical_Tech (67.6, 216) rect +24, Text_Planetary_Pop (178, 216).
            hud.layout().set_fallback(static_cast<uint32_t>(t.find("Text_Tactical_Tech")), {-hw + 91.6f, -hh + 216.0f});
            hud.layout().set_fallback(static_cast<uint32_t>(t.find("Text_Planetary_Pop")), {-hw + 178.0f, -hh + 216.0f});
            fr.cohesion_text.assign(cohesion, cohesion + std::strlen(cohesion));
            const hud_test::PlanetPanelTexts p = hud_test::planet_panel_texts(hud, fr);
            // The cohesion text alone at its natural width (no squeeze), in the name's style.
            HudTextStyle st;
            st.font = fonts.component_font(name_c.font_name, name_c.font_point_size, FontUse::Text, hud.canvas().font_height());
            st.align = TextAlign::Center;
            HudDrawList solo;
            add_text_block(solo, 0, HudList::Text, fonts, hud.canvas(), fr.cohesion_text, {0.0f, 0.0f}, 0.0f, st);
            const hud_test::TextRect natural = hud_test::added_text(hud_test::text_boxes(solo), {});
            const bool ok = !p.name.empty() && !p.tech.empty() && !p.pop.empty() && !p.cohesion.empty() &&
                            !p.cohesion.intersects(p.name) && !p.cohesion.intersects(p.tech) && !p.cohesion.intersects(p.pop) &&
                            p.cohesion.quads == natural.quads && p.cohesion.height() < 1.5f * natural.height() &&
                            p.cohesion.width() >= kCohesionMinWidthScale * natural.width() - 0.5f && p.cohesion.x0 > -hw &&
                            p.cohesion.y1 < hh && p.empty_digest_kept &&
                            p.cohesion.y0 >= p.name.y1 + 0.5f * p.name.height();  // #1094: clear of the panel's top frame
            if (!ok)
                std::printf("cohesion %ux%u: cohesion %.1f..%.1f x %.1f..%.1f (natural w %.1f), name %.1f..%.1f x %.1f..%.1f, tech %.1f..%.1f "
                            "x %.1f..%.1f, pop %.1f..%.1f x %.1f..%.1f\n",
                            w, h, p.cohesion.x0, p.cohesion.x1, p.cohesion.y0, p.cohesion.y1, natural.width(), p.name.x0, p.name.x1,
                            p.name.y0, p.name.y1, p.tech.x0, p.tech.x1, p.tech.y0, p.tech.y1, p.pop.x0, p.pop.x1, p.pop.y0, p.pop.y1);
            CHECK(ok);
        }
    // No cohesion text (retail, land battles): the line adds nothing.
    fr.cohesion_text.clear();
    hud.resize(1920, 1080);
    hud.build(fr, {}, {});
    const uint64_t retail = hud.draw_list().digest();
    fr.cohesion_text = U"Fleet cohesion: Loose (O)";
    hud.build(fr, {}, {});
    CHECK(hud.draw_list().digest() != retail);
    fr.cohesion_text.clear();
    hud.build(fr, {}, {});
    CHECK(hud.draw_list().digest() == retail);
    std::printf("cohesion: retail planet panel digest %016llx\n", static_cast<unsigned long long>(retail));
    // #157: the line is a button. Its hit box covers the drawn text; a left click there is FleetCohesionToggle, and
    // the hovered line is drawn light blue. Without a line there is no hit box.
    bool no_box = true;
    for (const HudHitBox& b : hud.hit_boxes()) no_box = no_box && b.component != kCohesionHitId;
    CHECK(no_box);
    fr.cohesion_text = U"Fleet cohesion: Tight (O)";
    const hud_test::TextRect line = hud_test::planet_panel_texts(hud, fr).cohesion;
    hud.build(fr, {}, {});
    HudHitBox cbox{};
    bool found = false;
    for (const HudHitBox& b : hud.hit_boxes())
        if (b.component == kCohesionHitId) {
            cbox = b;
            found = true;
        }
    CHECK(found);
    CHECK(cbox.min.x <= line.x0 + 0.5f && cbox.max.x >= line.x1 - 0.5f && cbox.min.y <= line.y0 + 2.0f && cbox.max.y >= line.y1 - 2.0f);
    const Vec2f c{0.5f * (cbox.min.x + cbox.max.x), 0.5f * (cbox.min.y + cbox.max.y)};
    const Vec2f px = hud.canvas().canvas_to_pixel(c.x, c.y);
    RoutedInput ri;
    ri.hover_component = hud.hit_test(static_cast<int32_t>(px.x), static_cast<int32_t>(px.y));
    CHECK(ri.hover_component == kCohesionHitId);
    ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, kCohesionHitId, 0, 0},
              {HudPointerEvent::Kind::Release, Button::Left, kCohesionHitId, 0, 0},
              {HudPointerEvent::Kind::Click, Button::Left, kCohesionHitId, 0, 0}};
    std::vector<commands::EventData> cmds;
    std::vector<HudAction> acts;
    const uint64_t plain = hud.draw_list().digest();
    hud.update_input(ri, false, false, 1.0, cmds, &acts);
    CHECK(cmds.empty() && acts.size() == 1 && acts[0].kind() == HudAction::Kind::FleetCohesionToggle &&
          acts[0].component == kCohesionHitId);
    hud.build(fr, {}, {});  // hovered: light blue
    CHECK(hud.draw_list().digest() != plain);
    ri.hover_component = -1;
    ri.hud.clear();
    acts.clear();
    hud.update_input(ri, false, false, 1.1, cmds, &acts);
    hud.build(fr, {}, {});
    CHECK(acts.empty() && hud.draw_list().digest() == plain);
}

// #2282 (0x31b590 / 0x30e660 / 0x30da30 [H], retail pictures F0 / X0): the command bar has one card per selected unit, and a squadron
// is one unit. The cards stand in blocks by first ability, two to a column, with the ability's button over the block's middle.
void test_selection_cards() {
    // Types: 0 corvette (ability 5), 1 fighter, 2 its squadron (ability 9, then 12), 3 plain ship, 4 a team of single cards.
    std::vector<HudTypeInfo> types(5);
    types[0].ability_slots[0] = 5;
    types[2].ability_slots[0] = 9;
    types[2].ability_slots[1] = 12;
    types[2].icon_name = "i_squadron.tga";
    types[4].homogeneous = false;
    std::vector<HudUnit> units;
    const auto add = [&](uint32_t id, uint32_t type, uint32_t team = 0, uint32_t team_type = 0) {
        HudUnit& u = units.emplace_back();
        u.id = id;
        u.type = type;
        u.owner = 0;
        u.selected = true;
        u.shield = 0.5f;
        u.team = team;
        u.team_type = team_type;
        return &u;
    };
    add(20, 3);
    for (uint32_t i = 0; i < 3; ++i) add(21 + i, 1, 90, 2)->health = 1.0f - 0.5f * static_cast<float>(i);
    for (uint32_t i = 0; i < 3; ++i) add(24 + i, 1, 91, 2);
    add(27, 0);
    add(28, 0);
    add(29, 0);
    std::vector<uint32_t> recharging;
    uint8_t active = 0, autofire = 0;
    HudProviders providers;
    providers.abilities = [&](const SelectedGroup& g, std::vector<HudAbility>& out) {
        const auto give = [&](uint8_t type) {
            HudAbility a;
            a.ability_type = type;
            a.icon = "i_" + std::to_string(type) + ".tga";
            a.active = type == active;
            a.autofire = type == autofire;
            a.recharge = std::find(recharging.begin(), recharging.end(), g.ids.front()) != recharging.end() ? 0.5f : 1.0f;
            out.push_back(a);
        };
        const uint32_t id = g.ids.front();
        if (id >= 27) give(5);
        else if (id >= 21) for (const uint8_t type : {uint8_t{9}, uint8_t{12}, uint8_t{30}}) give(type);
    };
    using Ids = std::vector<uint32_t>;
    SelectionCards c = selection_cards(units, types, providers, 24);
    // Block 0 (no ability): the plain ship. Block 5: three corvettes in two columns. Block 9: the two squadrons.
    CHECK(c.slots.size() == 8 && c.blocks.size() == 3 && c.ids.size() == 10);
    if (c.slots.size() != 8 || c.blocks.size() != 3) return;
    CHECK(c.slots[0].ids == Ids{20} && c.slots[1].ids.empty() && c.slots[2].ids == Ids{27} && c.slots[4].ids == Ids{29} &&
          c.slots[5].ids.empty());
    CHECK(c.slots[6].type == 2 && c.slots[6].ids == (Ids{21, 22, 23}) && c.slots[7].ids == (Ids{24, 25, 26}));
    CHECK(c.slots[6].health == 0.5f && c.slots[6].shield < 0.0f && c.slots[2].shield == 0.5f);  // the mean; no shield for a team
    CHECK(c.blocks[1].first_column == 1 && c.blocks[1].last_column == 2 && c.blocks[2].first_column == 3 && c.blocks[2].last_column == 3);
    // Buttons: ability 5 over columns 1..2 (place 3); 9 and 12 as a pair over column 3 (places 6, 7), moved left.
    CHECK(c.buttons.size() == 3 && c.buttons[0].ability.ability_type == 5 && c.buttons[0].place == 3 && c.buttons[0].shift == 0.0f &&
          c.buttons[0].users == (Ids{27, 28, 29}));
    CHECK(c.buttons.size() == 3 && c.buttons[1].place == 6 && c.buttons[2].place == 7 && c.buttons[2].ability.ability_type == 12 &&
          c.buttons[1].shift == -14.0f && c.buttons[2].shift == -14.0f && c.buttons[2].users.size() == 6);
    // The third ability has no button, but the hotkeys know it.
    CHECK(c.abilities.size() == 4 && c.abilities[2].ability.ability_type == 30 && c.abilities[2].users.size() == 6);
    // Clicks: a card among several blocks takes its block; Shift takes its unit out; with one block it is the unit alone.
    CHECK(card_select_ids(c, 2, false, false) == (Ids{27, 28, 29}));
    CHECK(card_select_ids(c, 6, true, false) == (Ids{20, 24, 25, 26, 27, 28, 29}));
    const std::vector<HudUnit> all = units;
    units.erase(units.begin(), units.begin() + 7);
    CHECK(card_select_ids(selection_cards(units, types, providers, 24), 1, false, false) == Ids{28});
    units = all;

    // Too few slots (8 needed): the largest group folds into one "x3" card without bars, then the next.
    c = selection_cards(units, types, providers, 6);
    CHECK(c.slots.size() == 6 && c.slots[2].cards == 3 && c.slots[2].ids == (Ids{27, 28, 29}) && c.slots[2].health < 0.0f &&
          c.slots[2].shield < 0.0f && c.slots[4].cards == 1);
    // A recharging unit does not share a card with the ready ones of its type.
    recharging = {27};
    units.erase(units.begin(), units.begin() + 7);
    add(30, 0);
    c = selection_cards(units, types, providers, 2);
    CHECK(c.slots.size() == 2 && c.slots[0].cards == 1 && c.slots[0].ids == Ids{27} && c.slots[1].cards == 3);
    // 0x3108b0: a card shows its first and second ability in small while that ability is on, recharging or on autofire.
    CHECK(c.slots[0].small_abilities[0].icon == "i_5.tga" && c.slots[0].small_abilities[0].recharge == 0.5f &&
          c.slots[0].small_abilities[1].icon.empty() && c.slots[1].small_abilities[0].icon.empty());
    units.clear();
    for (uint32_t i = 0; i < 3; ++i) add(21 + i, 1, 90, 2);
    active = autofire = 12;
    c = selection_cards(units, types, providers, 24);
    CHECK(c.slots.size() == 1 && c.slots[0].small_abilities[0].icon.empty() && c.slots[0].small_abilities[1].icon == "i_12.tga" &&
          c.slots[0].small_abilities[1].recharge == 1.0f && c.slots[0].small_abilities[1].autofire);
    active = 0;
    c = selection_cards(units, types, providers, 24);
    CHECK(c.slots[0].small_abilities[1].icon == "i_12.tga");  // autofire alone
    // Is_Homogeneous No: every member has its own card.
    units.clear();
    add(40, 3, 95, 4);
    add(41, 3, 95, 4);
    c = selection_cards(units, types, providers, 24);
    CHECK(c.slots.size() == 2 && c.slots[0].type == 3 && c.slots[0].shield == 0.5f);
}

// #2282 (0x3108b0 [H], retail picture F0): the small icon at 0.75 of its size at Icon_Offset, the second ability's at
// Upper_Effect_Offset, each with its own dial and autofire box.
void test_card_small_abilities() {
    std::string xml = hud_test::kComponentsXml;
    const std::string name = R"(<CommandBarComponent Name="s_select_00">)";
    CHECK(xml.find(name) != std::string::npos);
    if (xml.find(name) == std::string::npos) return;
    xml.insert(xml.find(name) + name.size(), R"(<Icon_Offset>-12 15</Icon_Offset><Upper_Effect_Offset>12 15</Upper_Effect_Offset>
        <Build_Texture_Name>dial.tga</Build_Texture_Name><Build_Dial_Offset>-12 15</Build_Dial_Offset><Build_Dial2_Offset>12 15</Build_Dial2_Offset>
        <Overlay_Texture_Name>box.tga</Overlay_Texture_Name><Overlay_Offset>-12 15</Overlay_Offset>
        <Overlay2_Texture_Name>box.tga</Overlay2_Texture_Name><Overlay2_Offset>12 15</Overlay2_Offset>)");
    ComponentTable t;
    t.parse(data::XmlDocument::parse(xml, "test.xml").root());
    const int32_t slot = t.find("s_select_00");
    CHECK(slot >= 0);
    if (slot < 0) return;
    TextureAtlas atlas = hud_test::make_atlas();
    atlas.add({"first.tga", 0, 200, 16, 16, true});
    atlas.add({"second.tga", 16, 200, 16, 16, true});
    atlas.add({"dial.tga", 32, 200, 16, 16, true});
    atlas.add({"box.tga", 48, 200, 20, 20, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    std::vector<HudTypeInfo> types(1);
    types[0].ability_slots[0] = 5;
    types[0].ability_slots[1] = 9;
    std::vector<HudUnit> units(1);
    units[0].id = 7;
    units[0].owner = 0;
    units[0].selected = true;
    HudAbility first, second;
    first.ability_type = 5;
    first.icon = "first.tga";
    second.ability_type = 9;
    second.icon = "second.tga";
    TacticalHudFrame fr;
    fr.world.view = top_view(1024, 768);
    fr.providers.abilities = [&](const SelectedGroup&, std::vector<HudAbility>& out) { out = {first, second}; };
    const Vec2f centre = hud.layout().placement(static_cast<uint32_t>(slot)).center;
    // The quad of that part of the atlas on any layer, relative to the card: its centre and its width.
    const auto drawn = [&](HudList list, long atlas_x) {
        std::vector<std::array<float, 3>> out;
        for (uint32_t layer = 0; layer < kHudLayers; ++layer)
            for (const HudQuad& q : hud.draw_list().items(layer, list)) {
                if (q.page != kHudPageAtlas || std::lround(q.uv0.x * 256.0f) != atlas_x || std::lround(q.uv0.y * 256.0f) != 200) continue;
                const Vec2f at{0.5f * (q.min.x + q.max.x) - centre.x, 0.5f * (q.min.y + q.max.y) - centre.y};
                if (std::abs(at.x) < 20.0f && at.y > 0.0f && at.y < 20.0f) out.push_back({at.x, at.y, q.max.x - q.min.x});
            }
        return out;
    };
    using Quads = std::vector<std::array<float, 3>>;
    hud.build(fr, units, types);
    CHECK(drawn(HudList::Alpha, 0).empty() && drawn(HudList::Alpha, 16).empty());  // both ready and off
    first.active = true;
    second.recharge = 0.25f;
    second.autofire = true;
    hud.build(fr, units, types);
    CHECK(drawn(HudList::Alpha, 0) == (Quads{{-12, 15, 12}}) && drawn(HudList::Alpha, 16) == (Quads{{12, 15, 12}}));
    CHECK(drawn(HudList::Additive, 32) == (Quads{{12, 15, 12}}));   // only the recharging one has a dial
    CHECK(drawn(HudList::Alpha, 48) == (Quads{{12, 15, 20}}));      // the box keeps its size
}

// #157 (docs/DECISIONS.md "Fleet and ship names"): a named ship has its own selection portrait, and that portrait's
// tooltip is its name; unnamed ships of its type share one portrait without a tooltip. Without names the panel is as before.
void test_tactical_named_portraits() {
    std::vector<HudUnit> units(3);
    for (size_t i = 0; i < units.size(); ++i) {
        units[i].id = static_cast<uint32_t>(10 + i);
        units[i].type = 1;
        units[i].owner = 0;
        units[i].selected = true;
    }
    std::vector<SelectedGroup> g = group_selection(units);
    CHECK(g.size() == 1 && g[0].ids.size() == 3 && g[0].name.empty());
    units[1].name = U"Home One";
    g = group_selection(units);
    CHECK(g.size() == 2 && g[0].ids == (std::vector<uint32_t>{10, 12}) && g[0].name.empty() && g[1].ids == (std::vector<uint32_t>{11}) &&
          g[1].name == U"Home One");
    const ComponentTable t = hud_test::load_table();
    const TextureAtlas atlas = hud_test::make_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    std::vector<HudTypeInfo> types(2);
    TacticalHudFrame fr;
    fr.world.view = top_view(1024, 768);
    hud.build(fr, units, types);
    const int32_t s0 = t.find("s_select_00"), s1 = t.find("s_select_01");
    CHECK(s0 >= 0 && s1 >= 0);
    if (s0 < 0 || s1 < 0) return;
    CHECK(hud.panel_groups().size() == 2);
    CHECK(hud.buttons().state(static_cast<uint32_t>(s0)).tooltip_text.empty());
    CHECK(hud.buttons().state(static_cast<uint32_t>(s1)).tooltip_text == U"Home One");
    units[1].name.clear();  // the name is gone (or another selection): no tooltip left on the slot
    hud.build(fr, units, types);
    CHECK(hud.panel_groups().size() == 1 && hud.buttons().state(static_cast<uint32_t>(s1)).tooltip_text.empty());
}

}  // namespace

int run_stage2_tests();  // test_hud_stage2.cpp

namespace {

// #2004: art the data names but the loaded atlas lacks draws nothing and is reported once. The white stand-in is for
// quads without art and for a HUD without an atlas.
void test_missing_atlas_art() {
    std::vector<std::string> warnings;
    log::set_sink([&](log::Level level, std::string_view, std::string_view message) {
        if (level == log::Level::Warn) warnings.emplace_back(message);
    });
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 64;
    atlas.add({"there.tga", 0, 0, 16, 16, true});
    HudDrawList dl;
    const auto draw = [&](const TextureAtlas& a, std::string_view name) {
        return add_atlas_quad(dl, 0, HudList::Alpha, a, name, {}, {}, 0.5f, Rgba8{}, {16, 16});
    };
    for (int frame = 0; frame < 3; ++frame) {
        CHECK(!draw(atlas, "i_not_in_atlas_2004.tga"));
        CHECK(!draw(atlas, "I_NOT_IN_ATLAS_2004.TGA"));
    }
    CHECK(dl.items(0, HudList::Alpha).empty());
    CHECK(warnings.size() == 1 && warnings.front().find("i_not_in_atlas_2004.tga") != std::string::npos);
    CHECK(draw(atlas, "there.tga") && draw(atlas, {}) && draw(TextureAtlas{}, "i_not_in_atlas_2004.tga"));
    const auto& quads = dl.items(0, HudList::Alpha);
    CHECK(quads.size() == 3 && quads[0].page == kHudPageAtlas && quads[1].page == kHudPageWhite && quads[2].page == kHudPageWhite);
    CHECK(warnings.size() == 1);
    log::set_sink(nullptr);
}

// #1148 (retail-422-space-squad-icons-bars-zoom, -space-fighters-selected-zoom, -byss-selected-isd, -byss-enemy-hover-zoom
// [M]): a squadron's icon sits above it with the squadron's bar and, own or allied, the start-force flag (st_garrison_icon)
// at the bar's right end; its frame is blue own, red hostile, gold selected. A ship's own icon (a hero's portrait) sits
// under its centre (#1825), with no bar and no flag.
void test_world_unit_icon_markers() {
    const char* xml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="st_garrison_icon"><Type>Button</Type><Icon_Texture_Name>i_garrison_flag.tga</Icon_Texture_Name></CommandBarComponent>
</CommandBarComponents>
)";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "markers.xml");
    CHECK(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    atlas.add({"i_garrison_flag.tga", 62, 0, 12, 12, true});
    atlas.add({"i_tie.tga", 0, 0, 16, 16, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    std::vector<HudTypeInfo> types(5);
    types[0].icon_name = "i_tie.tga";
    types[0].squadron_member = true;
    types[0].hide_health_bar = true;
    types[1].icon_name = "i_tie.tga";  // a hero ship: Piett's Accuser
    types[1].is_hero = true;
    types[1].hide_health_bar = true;
    types[2].icon_name = "i_tie.tga";  // #1548: an ordinary capital/frigate/corvette ship (no battlefield icon)
    types[2].hide_health_bar = true;
    types[3].icon_name = "i_tie.tga";  // #1548: a generic hero command ship
    types[3].generic_hero = true;
    types[3].hide_health_bar = true;
    types[4].icon_name = "i_tie.tga";  // #1548: a non-hero flagship with Show_Hero_Head
    types[4].show_hero_head = true;
    types[4].hide_health_bar = true;
    WorldHud wh;
    wh.bind(t);
    const HudCanvas cv = HudCanvas::make(1024, 768);
    WorldHudContext ctx;
    ctx.canvas = &cv;
    ctx.view = top_view(1024, 768);
    HudUnit u;
    u.id = 7;
    u.owner = 0;
    u.position = {100, 50, 0};
    u.radius = 20.0f;
    u.unit_icon = true;
    u.garrison_flag = true;
    const float s = ctx.unit_icon_size;
    struct Seen {
        bool frame_own = false, frame_hostile = false, frame_selected = false, bar = false, flag = false;
        Vec2f centre{};  // the icon's dark backing quad
    };
    auto run = [&](const HudUnit& x) {
        HudDrawList dl;
        wh.build(ctx, std::span<const HudUnit>(&x, 1), types, atlas, fonts, dl, nullptr);
        Seen r;
        for (const HudQuad& q : dl.items(0, HudList::Alpha)) {
            const float w = q.max.x - q.min.x, h = q.max.y - q.min.y;
            r.frame_own = r.frame_own || q.color == ctx.unit_icon_own;
            r.frame_hostile = r.frame_hostile || q.color == ctx.unit_icon_hostile;
            r.frame_selected = r.frame_selected || q.color == ctx.unit_icon_selected;
            if (std::fabs(w - s) < 1e-3f && std::fabs(h - 2.0f) < 1e-3f) r.bar = true;
            if (std::fabs(w - 12.0f) < 1e-3f && std::fabs(h - 12.0f) < 1e-3f) r.flag = true;
            if (std::fabs(w - s) < 1e-3f && std::fabs(h - s) < 1e-3f) r.centre = {0.5f * (q.min.x + q.max.x), 0.5f * (q.min.y + q.max.y)};
        }
        return r;
    };
    float px = 0, py = 0;
    CHECK(project(ctx.view, u.position, px, py));
    const Vec2f at = cv.pixel_to_canvas(px, py);
    {  // own squadron, unselected: blue frame above the squadron, bar with the start-force flag
        const Seen r = run(u);
        CHECK(r.frame_own && !r.frame_selected && r.bar && r.flag && r.centre.y > at.y);
    }
    {  // selected: gold frame
        HudUnit x = u;
        x.selected = true;
        const Seen r = run(x);
        CHECK(r.frame_selected && !r.frame_own && r.bar);
    }
    {  // hostile: red frame, no flag
        HudUnit x = u;
        x.owner = 5;
        const Seen r = run(x);
        CHECK(r.frame_hostile && !r.frame_own && r.bar && !r.flag);
    }
    {  // own squadron without the start-force flag (a Galactic Conquest battle): no flag
        HudUnit x = u;
        x.garrison_flag = false;
        CHECK(!run(x).flag);
    }
    {  // a hero ship (unselected, so no status record): its portrait on the hull, no bar, no flag
        HudUnit x = u;
        x.type = 1;
        const Seen r = run(x);
        CHECK(r.frame_own && !r.bar && !r.flag);
        // #1825 (0x3120c0 [H]): 0.048 of the screen's height under the object's position
        CHECK(std::fabs(r.centre.x - at.x) < 1e-3f && std::fabs(r.centre.y - (at.y - 0.048f * cv.height)) < 1e-3f);
        CHECK(wh.stats().unit_icons == 1);
    }
    {  // #1548: an ordinary space ship gets no battlefield portrait icon (friendly or hostile, selected or unselected)
        CHECK(!space_unit_icon(types[2]));
        for (int32_t owner : {0, 5})
            for (bool sel : {false, true}) {
                HudUnit x = u;
                x.type = 2;
                x.owner = owner;
                x.selected = sel;
                (void)run(x);
                CHECK(wh.stats().unit_icons == 0);
            }
    }
    {  // #1548: generic hero and Show_Hero_Head command ships keep battlefield portrait icons
        CHECK(space_unit_icon(types[0]) && space_unit_icon(types[1]) && space_unit_icon(types[3]) && space_unit_icon(types[4]));
        for (uint32_t ti : {3u, 4u}) {
            HudUnit x = u;
            x.type = ti;
            const Seen r = run(x);
            CHECK(r.frame_own && !r.bar && !r.flag && wh.stats().unit_icons == 1);
        }
    }
    {  // #2282 (0x31de70 [H], retail picture X0): a selected squadron in space has its icon and no bar per fighter; its control
       // group's digit is the grab bar's text, at Text_Offset from the icon's centre.
        const auto doc2 = data::XmlDocument::parse(R"(<CommandBarComponents><CommandBarComponent Name="st_grab_bar"><Type>TextButton</Type>
          <Text_Offset>-10 -6</Text_Offset></CommandBarComponent></CommandBarComponents>)", "digit.xml");
        ComponentTable digit;
        digit.parse(doc2.root());
        WorldHud space;
        space.bind(digit);
        HudUnit squad[3] = {u, u, u};
        for (uint32_t i = 0; i < 3; ++i) {
            squad[i].id = 7 + i;
            squad[i].selected = true;
            squad[i].unit_icon = i == 0;
            squad[i].control_group = 1;
            squad[i].team = 90;
        }
        HudDrawList dl;
        space.build(ctx, squad, types, atlas, fonts, dl, nullptr);
        CHECK(space.stats().unit_icons == 1 && space.stats().bars == 0 && space.stats().brackets == 0 && space.stats().group_numbers == 1);
        const auto text = dl.items(0, HudList::Text);
        CHECK(!text.empty());
        if (!text.empty()) CHECK(0.5f * (text[0].min.x + text[0].max.x) < at.x);
        types[0].hide_health_bar = false;  // whatever the fighter's type says
        space.build(ctx, squad, types, atlas, fonts, dl, nullptr);
        CHECK(space.stats().bars == 0);
        types[0].hide_health_bar = true;
    }
    // #1781: the authored grab bar is tinted by owner, with an independent hover or selected frame.
    const auto frame_doc = data::XmlDocument::parse(R"(<CommandBarComponents>
      <CommandBarComponent Name="st_grab_bar"><Type>TextButton</Type>
        <Blank_Texture_Name>corners.tga</Blank_Texture_Name><Color>255 255 255 210</Color>
        <Mouse_Over_Texture_Name>over.tga</Mouse_Over_Texture_Name>
        <Selected_Texture_Name>selected.tga</Selected_Texture_Name>
      </CommandBarComponent>
    </CommandBarComponents>)", "grab.xml");
    ComponentTable frames;
    frames.parse(frame_doc.root());
    wh.bind(frames);
    const Seen fallback = run(u);
    CHECK(fallback.frame_own);  // missing art keeps the old frame
    {
        const auto valid = atlas;
        atlas.add({"corners.tga", 80, 0, 0, 24, true});
        CHECK(run(u).frame_own);
        atlas = valid;
    }
    atlas.add({"corners.tga", 80, 0, 24, 24, true});
    atlas.add({"over.tga", 112, 0, 24, 24, true});
    {
        HudUnit selected = u;
        selected.selected = true;
        CHECK(run(selected).frame_selected);  // blank present but selected tile missing
    }
    atlas.add({"selected.tga", 144, 0, 24, 24, true});
    for (const std::string flag : {"Selected_Alpha", "Swap_Texture"}) {
        const auto alpha_doc = data::XmlDocument::parse(
            "<CommandBarComponents><CommandBarComponent Name=\"st_grab_bar\"><Type>TextButton</Type>"
            "<Blank_Texture_Name>corners.tga</Blank_Texture_Name><Selected_Texture_Name>selected.tga</Selected_Texture_Name>"
            "<" + flag + ">Yes</" + flag + "></CommandBarComponent></CommandBarComponents>", "alpha.xml");
        ComponentTable alpha;
        alpha.parse(alpha_doc.root());
        wh.bind(alpha);
        HudDrawList dl;
        HudUnit selected = u;
        selected.selected = true;
        wh.build(ctx, std::span<const HudUnit>(&selected, 1), types, atlas, fonts, dl, nullptr);
        bool found = false;
        for (const auto& q : dl.items(0, HudList::Alpha))
            if (q.page == kHudPageAtlas && std::fabs(q.uv0.x * 256.0f - 144.0f) < 1.0f) found = true;
        CHECK(found);
        wh.bind(frames);
    }
    auto check_frame = [&](const HudUnit& unit, int state_x) {
        HudDrawList dl;
        wh.build(ctx, std::span<const HudUnit>(&unit, 1), types, atlas, fonts, dl, nullptr);
        auto tile = [](const HudQuad& q, int left) {
            return q.page == kHudPageAtlas && std::fabs(q.uv0.x * 256.0f - static_cast<float>(left)) < 1.0f;
        };
        int corners = 0, overlays = 0, portraits = 0;
        Rgba8 tint = unit.team_color;
        tint.a = 210;
        for (const HudQuad& q : dl.items(0, HudList::Alpha)) {
            CHECK(q.base_mip_only == tile(q, 80));
            if (tile(q, 80)) {
                CHECK(near(q.max.x - q.min.x, 24.0f, 1e-3f));
                if (unit.type == 0) CHECK(near(q.min.y, fallback.centre.y - s * 0.5f, 1e-3f));
                CHECK(q.color == tint);
                ++corners;
            }
            if (tile(q, 0)) {  // #1825: the portrait takes the owner's colour too, selected or not
                CHECK(q.color == tint);
                ++portraits;
            }
            CHECK(q.color != ctx.unit_icon_own && q.color != ctx.unit_icon_hostile && q.color != ctx.unit_icon_selected);
        }
        for (const HudQuad& q : dl.items(0, HudList::Additive)) {
            if (!tile(q, 112) && !tile(q, 144)) continue;
            CHECK(q.base_mip_only);
            CHECK(tile(q, state_x) && q.color == Rgba8{});
            ++overlays;
        }
        CHECK(corners == 1 && overlays == (state_x ? 1 : 0) && portraits == 1);
        std::vector<HudVertex> vertices;
        std::vector<uint32_t> indices;
        std::vector<HudDrawList::Batch> batches;
        dl.build_geometry(0, HudList::Alpha, vertices, indices, batches);
        size_t base_mip_vertices = 0;
        for (const auto& v : vertices)
            if (v.gradient_scale == 0.0f) ++base_mip_vertices;
        CHECK(base_mip_vertices == 4 && vertices.size() > base_mip_vertices);
    };
    u.team_color = {239, 139, 9, 255};
    check_frame(u, 0);
    ctx.icon_cursor = fallback.centre;
    check_frame(u, 112);
    {
        HudUnit pair[] = {u, u};
        pair[0].id = 42;
        pair[0].position.x += 2.0f;
        HudDrawList dl;
        wh.build(ctx, pair, types, atlas, fonts, dl, nullptr);
        const auto& over = dl.items(0, HudList::Additive);
        CHECK(over.size() == 1);
        if (!over.empty()) CHECK(near(0.5f * (over.front().min.x + over.front().max.x), fallback.centre.x, 1e-3f));
    }
    ctx.icon_cursor.reset();
    check_frame(u, 0);
    u.hovered = true;
    check_frame(u, 0);  // a world pick alone cannot light a portrait under the UI
    ctx.icon_cursor = fallback.centre;
    check_frame(u, 112);
    u.selected = true;
    check_frame(u, 144);
    u.hovered = false;
    ctx.icon_cursor.reset();
    check_frame(u, 144);
    u.selected = false;
    check_frame(u, 0);
    u.owner = 5;
    u.team_color = {243, 243, 243, 255};
    check_frame(u, 0);
    ctx.icon_cursor = fallback.centre;
    check_frame(u, 112);
    // #1825 (0x3120c0 -> 0x311ab0 [H]): a hero's icon is the same grab bar, so it has no closed border of its own.
    ctx.icon_cursor.reset();
    for (const uint32_t type : {1u, 3u, 4u}) {
        u.type = type;
        u.selected = false;
        check_frame(u, 0);
        u.selected = true;
        check_frame(u, 144);
    }
    u.type = 2;  // an ordinary ship has no icon in either state
    for (const bool selected : {false, true}) {
        u.selected = selected;
        const Seen r = run(u);
        CHECK(!r.frame_own && !r.frame_hostile && !r.frame_selected && wh.stats().unit_icons == 0);
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_ui_hud_tests") {
    const bool do_syn = alamo::test::run_synthetic_part();
    const bool do_retail = alamo::test::run_retail_part();
    if (do_syn) test_canvas();
    if (do_syn || do_retail) test_components();
    if (do_syn) {
        test_atlas_text();
        test_pseudo_localize();
        test_layout();
        test_draw_list();
        test_text();
        test_component_font_bold();
    }
    if (do_syn || do_retail) test_game_fonts();
    if (do_syn) {
        test_world();
        test_reinforce_regions();
        test_world_status_icons();  // #475
        test_missing_atlas_art();  // #2004
        test_world_unit_icon_markers();  // #1148
        test_record_bars_1121();
        test_world_ability_icons();  // #476
        test_routing();
        test_tactical_hud();
        test_tactical_hud_fleet_groups();  // #174
        test_tactical_hud_fleet_outline();  // #178
        test_tactical_panels();
        test_tactical_cohesion_line();  // #597
        test_tactical_named_portraits();  // #157
        test_selection_cards();  // #2282
        test_card_small_abilities();  // #2282
    }
    if (do_syn || do_retail) g_fail += run_stage2_tests();
    if (g_fail) {
        std::printf("alamo_ui_hud_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_ui_hud_tests: all passed\n");
    return 0;
}
