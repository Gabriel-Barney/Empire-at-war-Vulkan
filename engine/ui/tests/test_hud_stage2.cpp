// alamo_ui_hud_tests, P2 stage 2 part (CPU): shell .alo bones / placeholder rects / _ALT faction meshes (synthetic
// model, and the real i_tactical_controls.alo when ALAMO_FOC_DATA is set), the 153-slot hotkey table + dispatch,
// Max_Text_Width wrapping, button states / SFX hooks / tooltips, radar settings / image / events / mapping,
// waypoint lines / move acknowledgements / hard-point reticles, and the TacticalHud stage-2 panels + actions.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <utility>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "alamo/commands/fleet_group.hpp"
#include "alamo/data/xml.hpp"
#define ALAMO_TEST_NO_CHECK_MACRO
#include "alamo/test/support.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/hotkeys.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "alamo/ui/ground_tint.hpp"
#include "alamo/ui/hud_buttons.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/hud_markers.hpp"
#include "alamo/ui/hud_radar.hpp"
#include "alamo/ui/gui_script.hpp"
#include "alamo/ui/orders.hpp"
#include "alamo/ui/picking.hpp"
#include "alamo/ui/tactical_hud.hpp"
#include "hud_test_data.hpp"
#ifdef ALAMO_UI_HAVE_ASSETS
#include "alamo/assets/model.hpp"
#include "alamo/ui/hud_shell.hpp"
#endif
#ifdef ALAMO_UI_HAVE_VFS
#include "alamo/vfs/vfs.hpp"
#endif

using namespace alamo;
using namespace alamo::ui;

namespace {

// #1094: the top edge of i_main_skirmish's planet panel frame, in canvas units over the bottom edge.
constexpr float kPanelFrameTop = 267.0f;

int g_fail2 = 0;
#define CHECK2(c)                                                    \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail2;                                               \
        }                                                            \
    } while (0)

bool near2(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

View top_view2(uint32_t w, uint32_t h, float height = 1000.0f) {
    CameraParams p;
    p.eye = {0, -0.001f, height};
    p.target = {0, 0, 0};
    p.fov_x = 0.9599311f;
    p.znear = 10.0f;
    p.zfar = 7000.0f;
    return make_view(p, w, h);
}

const char* kStage2Xml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="i_main_skirmish"><Model_Name>i_tactical_controls.alo</Model_Name><Type>Shell</Type>
    <Model_Offset_X>True</Model_Offset_X><Model_Offset_Y>True</Model_Offset_Y><Hidden>True</Hidden></CommandBarComponent>
  <CommandBarComponent Name="s_select_00"><Type>TextButton</Type><Base_Layer>4</Base_Layer>
    <Blank_Texture_Name>i_button_pad_rebel.tga i_button_pad_empire.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="s_select_01"><Type>TextButton</Type><Base_Layer>4</Base_Layer>
    <Blank_Texture_Name>i_button_pad_rebel.tga i_button_pad_empire.tga</Blank_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="special_button_00"><Type>TextButton</Type><Base_Layer>4</Base_Layer>
    <Blank_Texture_Name>i_special_border_button.tga</Blank_Texture_Name><Build_Texture_Name>i_button_sa_recharge.tga</Build_Texture_Name>
    <Overlay_Texture_Name>i_sa_ami_box.tga</Overlay_Texture_Name><Click_SFX>GUI_Button_Press_2_SFX</Click_SFX>
    <Disabled_Texture_Name>i_special_border_button.tga</Disabled_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="special_button_01"><Type>TextButton</Type><Base_Layer>4</Base_Layer>
    <Blank_Texture_Name>i_special_border_button.tga</Blank_Texture_Name><Build_Texture_Name>i_button_sa_recharge.tga</Build_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="special_border_00"><Type>TextButton</Type><Base_Layer>2</Base_Layer>
    <Icon_Alternate_Texture_Name>i_special_border_full.tga i_special_border_left.tga i_special_border_center.tga i_special_border_right.tga</Icon_Alternate_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="tqueue00"><Type>TextButton</Type><No_Hidden_Collision>True</No_Hidden_Collision><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name>
    <Build_Texture_Name>i_button_build.tga</Build_Texture_Name><Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size></CommandBarComponent>
  <CommandBarComponent Name="tqueue05"><Type>TextButton</Type><No_Hidden_Collision>True</No_Hidden_Collision><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name>
    <Build_Texture_Name>i_button_build.tga</Build_Texture_Name><Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size><Text_Offset>-3 -20</Text_Offset></CommandBarComponent>
  <CommandBarComponent Name="tqueue06"><Type>TextButton</Type><No_Hidden_Collision>True</No_Hidden_Collision><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name>
    <Build_Texture_Name>i_button_build.tga</Build_Texture_Name><Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size></CommandBarComponent>
  <CommandBarComponent Name="Build_00"><Type>TextButton</Type><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name>
    <Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>7</Font_Point_Size><Text_Offset2>0 -20</Text_Offset2>
    <Tooltip_Text>TEXT_PRODUCTION_QUEUE_FULL TEXT_PRODUCTION_POP_CAP_REACHED TEXT_PRODUCTION_INSUFFICIENT_FUNDS</Tooltip_Text></CommandBarComponent>
  <CommandBarComponent Name="Build_01"><Type>TextButton</Type><Blank_Texture_Name>i_button_hologram.tga</Blank_Texture_Name>
    <Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>7</Font_Point_Size><Text_Offset2>0 -20</Text_Offset2>
    <Tooltip_Text>TEXT_PRODUCTION_QUEUE_FULL TEXT_PRODUCTION_POP_CAP_REACHED TEXT_PRODUCTION_INSUFFICIENT_FUNDS</Tooltip_Text></CommandBarComponent>
  <CommandBarComponent Name="r_0000"><Type>TextButton</Type><Drag_And_Drop>True</Drag_And_Drop><Mouse_Over_Texture_Name>i_button_unit_frame_select.tga</Mouse_Over_Texture_Name>
    <Disabled_Texture_Name>i_button_reinforce_disabled.tga</Disabled_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="b_retreat"><Type>Button</Type><Blank_Texture_Name>i_button_back_new.tga</Blank_Texture_Name>
    <Icon_Alternate_Texture_Name>i_button_command_bar_retreat.tga i_button_command_bar_retreat.tga</Icon_Alternate_Texture_Name>
    <Mouse_Over_Texture_Name>i_button_heros_over.tga</Mouse_Over_Texture_Name><Tooltip_Text>TEXT_TOOLTIP_RETREAT_BUTTON</Tooltip_Text></CommandBarComponent>
  <CommandBarComponent Name="b_option_t"><Type>TextButton</Type>
    <Icon_Texture_Name>i_button_command_bar_options.tga</Icon_Texture_Name>
    <Mouse_Over_Texture_Name>i_button_command_bar_options_over.tga</Mouse_Over_Texture_Name>
    <Selected_Texture_Name>i_button_command_bar_options_press.tga</Selected_Texture_Name>
    <Disabled_Texture_Name>i_button_command_bar_options_disabled.tga</Disabled_Texture_Name>
    <Tooltip_Text>TEXT_BUTTON_MAIN_MENU TEXT_SECOND</Tooltip_Text><Toggle>True</Toggle>
    <Mouse_Over_SFX>GUI_Highlight_Mouse_Over</Mouse_Over_SFX><Click_SFX>GUI_Button_Press_2_SFX</Click_SFX>
    <Disabled_Darken>True</Disabled_Darken><Blink_Duration>3.0</Blink_Duration><Blink_Rate>0.15</Blink_Rate></CommandBarComponent>
  <CommandBarComponent Name="b_hidden_t"><Type>Button</Type><Hidden>True</Hidden><Icon_Texture_Name>i_button_heros_over.tga</Icon_Texture_Name></CommandBarComponent>
  <CommandBarComponent Name="radar"><Type>Button</Type><Size>171 175</Size></CommandBarComponent>
  <CommandBarComponent Name="radar_blip"><Type>Button</Type><Base_Layer>5</Base_Layer><No_Shell>True</No_Shell></CommandBarComponent>
  <CommandBarComponent Name="tooltip_back"><Type>TextButton</Type><Blank_Texture_Name>i_tooltip_back.tga</Blank_Texture_Name>
    <No_Shell>True</No_Shell><Base_Layer>10</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="tooltip_left_text"><Type>TextButton</Type><Font_Name>Arial</Font_Name><Font_Point_Size>7</Font_Point_Size>
    <No_Shell>True</No_Shell><Base_Layer>10</Base_Layer><Max_Text_Width>110</Max_Text_Width></CommandBarComponent>
</CommandBarComponents>)";

ComponentTable stage2_table() {
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kStage2Xml), "stage2.xml");
    if (doc.ok()) t.parse(doc.root());
    return t;
}

TextureAtlas stage2_atlas() {
    TextureAtlas a = hud_test::make_atlas();
    a.add({"i_special_border_button.tga", 0, 100, 24, 25, true});
    a.add({"i_button_sa_recharge.tga", 30, 100, 24, 25, true});
    a.add({"i_sa_ami_box.tga", 60, 100, 10, 10, true});
    a.add({"i_special_border_full.tga", 0, 130, 54, 119, true});
    a.add({"i_special_border_left.tga", 0, 130, 54, 119, true});
    a.add({"i_button_hologram.tga", 160, 0, 54, 54, true});
    a.add({"i_button_build.tga", 160, 60, 54, 54, true});
    a.add({"i_button_back_new.tga", 200, 100, 36, 36, true});
    a.add({"i_button_command_bar_retreat.tga", 200, 140, 30, 30, true});
    a.add({"i_button_heros_over.tga", 200, 180, 36, 36, true});
    a.add({"i_button_command_bar_options.tga", 100, 200, 24, 24, true});
    a.add({"i_button_command_bar_options_over.tga", 130, 200, 24, 24, true});
    a.add({"i_button_command_bar_options_press.tga", 160, 200, 24, 24, true});
    a.add({"i_button_command_bar_options_disabled.tga", 190, 200, 24, 24, true});
    a.add({"i_tooltip_back.tga", 220, 220, 32, 32, true});
    a.add({"i_icon_unit.tga", 64, 160, 30, 30, true});
    return a;
}

InputState keys_frame(std::initializer_list<uint16_t> pressed, bool shift = false, bool ctrl = false, bool alt = false) {
    InputState in;
    InputFrame f;
    in.update(f);  // previous frame: nothing held
    for (uint16_t k : pressed) {
        f.keys_down.set(k);
        f.keys_pressed.set(k);
    }
    if (shift) f.keys_down.set(vk::kShift);
    if (ctrl) f.keys_down.set(vk::kControl);
    if (alt) f.keys_down.set(vk::kAlt);
    in.update(f);
    return in;
}

// #598 [port: Gabriel] fleet groups: two groups, 7 = {20, 21, 23} and 8 = {22}, with 20, 21 and 22 selected, so group 7's
// tab carries Merge (the selection spans two groups) and Split (group 7 is partly selected). Every group has an ability,
// so the ability buttons are drawn too.
struct FleetTabScene {
    std::vector<HudUnit> units;
    std::vector<HudFleetGroup> fleets;
    std::vector<HudTypeInfo> types = std::vector<HudTypeInfo>(2);
    TacticalHudFrame frame;
};

FleetTabScene fleet_tab_scene(uint32_t w, uint32_t h) {
    FleetTabScene s;
    for (uint32_t i = 0; i < 4; ++i) {
        HudUnit u;
        u.id = 20 + i;
        u.type = i < 2 ? 0u : 1u;
        u.owner = 0;
        u.selected = i != 3;
        u.position = {static_cast<float>(i) * 100.0f - 100.0f, 50.0f, 0};
        s.units.push_back(u);
    }
    s.fleets = {HudFleetGroup{7, U"Vanguard", true, {20, 21, 23}}, HudFleetGroup{8, U"", false, {22}}};
    s.frame.world.view = top_view2(w, h);
    s.frame.time = 1.0;
    s.frame.fleet_groups = s.fleets;
    s.frame.providers.abilities = [](const SelectedGroup& g, std::vector<HudAbility>& out) {
        HudAbility a;
        a.ability_type = g.type == 0 ? 7 : 12;
        a.icon = "i_icon_unit.tga";
        out.push_back(a);
    };
    return s;
}

// The centre of every fleet tab, Merge and Split hit box hits that box, not an ability button or another tab. Returns how
// many such boxes the build has.
uint32_t check_fleet_targets_on_top(const TacticalHud& hud, const char* what) {
    uint32_t n = 0;
    for (const HudHitBox& b : hud.hit_boxes()) {
        const bool fleet = (b.component >= kFleetTabHitBase && b.component < kFleetTabHitBase + 0x100) ||
                           (b.component >= kFleetMergeHitBase && b.component < kFleetMergeHitBase + 0x100) ||
                           (b.component >= kFleetSplitHitBase && b.component < kFleetSplitHitBase + 0x100);
        if (!fleet) continue;
        ++n;
        const Vec2f c{0.5f * (b.min.x + b.max.x), 0.5f * (b.min.y + b.max.y)};
        const Vec2f px = hud.canvas().canvas_to_pixel(c.x, c.y);
        const int32_t got = hud.hit_test(static_cast<int32_t>(px.x), static_cast<int32_t>(px.y));
        if (got != b.component)
            std::printf("%s: fleet box 0x%08x at (%.1f, %.1f) layer %u is covered by component 0x%08x\n", what,
                        static_cast<unsigned>(b.component), static_cast<double>(c.x), static_cast<double>(c.y), b.layer,
                        static_cast<unsigned>(got));
        CHECK2(got == b.component);
    }
    return n;
}

// The centre of every drawn ability button still hits that button (the fleet tabs take nothing from it).
uint32_t check_abilities_on_top(const TacticalHud& hud, const ComponentTable& t, const char* what) {
    uint32_t n = 0;
    for (const HudHitBox& b : hud.hit_boxes()) {
        if (b.component < 0 || static_cast<size_t>(b.component) >= t.size()) continue;
        if (t[static_cast<size_t>(b.component)].name.rfind("special_button_", 0) != 0) continue;
        ++n;
        const Vec2f c{0.5f * (b.min.x + b.max.x), 0.5f * (b.min.y + b.max.y)};
        const Vec2f px = hud.canvas().canvas_to_pixel(c.x, c.y);
        const int32_t got = hud.hit_test(static_cast<int32_t>(px.x), static_cast<int32_t>(px.y));
        if (got != b.component)
            std::printf("%s: ability %s at (%.1f, %.1f) is covered by component 0x%08x\n", what,
                        t[static_cast<size_t>(b.component)].name.c_str(), static_cast<double>(c.x), static_cast<double>(c.y),
                        static_cast<unsigned>(got));
        CHECK2(got == b.component);
    }
    return n;
}

// #598: in the fallback layout the band above the panel's first row is the ability row; the tabs and their Merge / Split
// buttons stay clickable, and so do the abilities.
void test_tactical_fleet_tabs_fallback() {
    const ComponentTable t = stage2_table();
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}}) {
        hud.resize(w, h);
        FleetTabScene s = fleet_tab_scene(w, h);
        TacticalHudFrame off = s.frame;
        off.fleet_groups = {};
        hud.build(off, s.units, s.types);
        const uint64_t retail = hud.draw_list().digest();
        hud.build(s.frame, s.units, s.types);  // fleet groups off: the feed changes nothing
        CHECK2(hud.draw_list().digest() == retail && hud.stats().fleet_tabs == 0);
        s.frame.fleet_groups_on = true;
        hud.build(s.frame, s.units, s.types);
        CHECK2(hud.stats().ability_buttons == 2 && hud.stats().fleet_tabs == 2);
        CHECK2(check_fleet_targets_on_top(hud, "fallback") == 4);  // two tabs, Merge, Split
        CHECK2(check_abilities_on_top(hud, t, "fallback") == 2);
    }
}

// ------------------------------------------------------------------------------------------- shells
#ifdef ALAMO_UI_HAVE_ASSETS
std::shared_ptr<assets::ModelAsset> synthetic_shell() {
    auto m = std::make_shared<assets::ModelAsset>();
    m->name = "I_TACTICAL_CONTROLS.ALO";
    assets::Skeleton& sk = m->skeleton;
    auto bone = [&](const char* n, int32_t parent, float x, float y, float z) {
        sk.names.emplace_back(n);
        sk.parents.push_back(parent);
        sk.visible.push_back(1);
        sk.billboard_mode.push_back(0);
        assets::Mat3x4 l;
        l.m[0][3] = x;
        l.m[1][3] = y;
        l.m[2][3] = z;
        sk.bind_local.push_back(l);
    };
    bone("Root", -1, 0, 0, 0);
    bone("s_select_00", 0, 380, 93, 4);
    bone("radar", 0, 102, 98, 0);
    bone("special_border_11", 0, 985, 70.5f, 1);
    bone("special_button_22", 3, 0, 61.5f, 1);
    bone("Empire_Faceplate_ALT0", 0, 511, 127, -1);
    bone("Rebel_Faceplate_ALT1", 0, 511, 127, -1);
    sk.finalize();
    auto mesh = [&](const char* n, uint32_t b, bool hidden, float hx, float hy, float cx = 0, float cy = 0) {
        assets::MeshInfo mi;
        mi.name = n;
        mi.attach_bone = b;
        mi.hidden = hidden;
        mi.file_bounds = {{cx - hx, cy - hy, 0}, {cx + hx, cy + hy, 0}};
        m->meshes.push_back(mi);
    };
    mesh("s_select_00", 1, true, 25, 25);
    mesh("radar", 2, true, 87.5f, 87.5f);
    mesh("special_button_22", 4, true, 12, 12.5f);
    mesh("Empire_Faceplate_ALT0", 5, false, 539, 142, 27, 14);
    mesh("Rebel_Faceplate_ALT1", 6, false, 539, 142, 27, 14);
    return m;
}

void test_garrison_board_opacity() {
    // TR's land_art_ALT0 has a transparent Diffuse. Retail sets its alpha at runtime.
    auto model = synthetic_shell();
    model->meshes[3].name = "land_art_ALT0";
    assets::MaterialParam diffuse;
    diffuse.name = "Diffuse";
    diffuse.type = assets::ParamType::Float4;
    diffuse.value = {0.2f, 0.3f, 0.4f, 0.0f};
    for (uint32_t mesh : {3u, 4u}) {
        auto& sub = model->submeshes.emplace_back();
        sub.mesh = mesh;
        sub.material.params.push_back(diffuse);
    }
    ShellSet set;
    CHECK2(set.load(stage2_table(), [&](std::string_view) { return model; }) == 1);
    if (set.shells().empty()) return;
    const auto& shell = set.shells().front();
    const auto& parts = shell.model->submeshes;
    const auto& color = parts[0].material.params.front().value;
    CHECK2(color.w == 1.0f && color.x == 0.2f && color.y == 0.3f && color.z == 0.4f);
    CHECK2(parts[1].material.params.front().value.w == 0.0f);
    CHECK2(model->submeshes[0].material.params.front().value.w == 0.0f);
    set.set_mesh_alpha(shell.component, "land_art_ALT", 0.25f);
    CHECK2(shell.mask_main.size() > 3 && shell.mask_faded.size() > 3 && shell.mask_main[3] && !shell.mask_faded[3] && shell.fade_alpha == 0.25f);
}

void test_shell_models() {
    CHECK2(shell_alt_index("Empire_Faceplate_ALT0") == 0 && shell_alt_index("b_Help_Droid_Rebel_alt1") == 1 &&
           shell_alt_index("x_ALT12") == 12 && shell_alt_index("a_ALT") == -1 && shell_alt_index("a_ALTx") == -1 &&
           shell_alt_index("radar") == -1 && shell_alt_index("reinforcement_window_ALT4") == 4);
    const auto model = synthetic_shell();
    const ShellModelInfo info = shell_model_info(*model);
    CHECK2(info.bones.size() == 6 && info.meshes.size() == 5);
    const ShellBone* b22 = nullptr;
    for (const ShellBone& b : info.bones)
        if (b.name == "special_button_22") b22 = &b;
    CHECK2(b22 && near2(b22->x, 985) && near2(b22->y, 132) && near2(b22->z, 2) && near2(b22->half_size.x, 12));
    CHECK2(info.bones[0].name == "s_select_00" && near2(info.bones[0].half_size.x, 25) && near2(info.bones[0].z, 4));
    CHECK2(info.bones[4].name == "Empire_Faceplate_ALT0" && near2(info.bones[4].rect_center.x, 27));
    CHECK2(info.meshes[3].alt == 0 && info.meshes[4].alt == 1 && info.meshes[0].alt == -1 && info.meshes[0].hidden);
    const std::vector<uint8_t> m0 = shell_mesh_hidden(info, 0), m1 = shell_mesh_hidden(info, 1);
    CHECK2((m0 == std::vector<uint8_t>{1, 1, 1, 0, 1}) && (m1 == std::vector<uint8_t>{1, 1, 1, 1, 0}));
    {  // A bone turned 90 degrees about Z (Thrawn's Revenge's GC menu rows): a 15 x 100 bone-frame mesh, off-centre by
       // (0, 20), is a 100 x 15 rectangle in the model, off-centre by (-20, 0).
        assets::ModelAsset rm;
        rm.skeleton.names = {"Root", "inf_map_04"};
        rm.skeleton.parents = {-1, 0};
        rm.skeleton.visible = {1, 1};
        rm.skeleton.billboard_mode = {0, 0};
        assets::Mat3x4 rot;
        rot.m[0][0] = 0; rot.m[0][1] = -1; rot.m[1][0] = 1; rot.m[1][1] = 0;
        rot.m[0][3] = -410; rot.m[1][3] = 45;
        rm.skeleton.bind_local = {assets::Mat3x4{}, rot};
        rm.skeleton.finalize();
        assets::MeshInfo mi;
        mi.name = "inf_map_04";
        mi.attach_bone = 1;
        mi.file_bounds = {{-15, 20 - 100, 0}, {15, 20 + 100, 0}};
        rm.meshes.push_back(mi);
        const ShellModelInfo ri = shell_model_info(rm);
        CHECK2(ri.bones.size() == 1 && near2(ri.bones[0].half_size.x, 100) && near2(ri.bones[0].half_size.y, 15) &&
               near2(ri.bones[0].rect_center.x, -20) && near2(ri.bones[0].rect_center.y, 0) && near2(ri.bones[0].x, -410));
    }

    const ComponentTable t = stage2_table();
    ShellSet set;
    std::vector<std::string> missing;
    const size_t n = set.load(
        t, [&](std::string_view name) -> std::shared_ptr<const assets::ModelAsset> {
            return name == "i_tactical_controls.alo" ? model : nullptr;
        },
        {}, &missing);
    CHECK2(n == 1 && missing.empty() && set.shells()[0].component == static_cast<uint32_t>(t.find("i_main_skirmish")));
    set.set_alt(set.shells()[0].component, 1);
    CHECK2(set.shells()[0].mesh_hidden == m1);
    CHECK2(!set.shells()[0].dialog_scene);
    {  // Dialog_Scene (Thrawn's Revenge's GC menu backdrop s_shield_24): drawn at ShellModels half 2, not half 0.
        ComponentTable dt;
        const data::XmlDocument dd = data::XmlDocument::parse(
            std::string_view("<C><CommandBarComponent Name=\"s_shield_24\"><Type>Shell</Type>"
                             "<Model_Name>i_tactical_controls.alo</Model_Name><Dialog_Scene>True</Dialog_Scene>"
                             "</CommandBarComponent></C>"),
            "dialog.xml");
        if (dd.ok()) dt.parse(dd.root());
        ShellSet ds;
        CHECK2(ds.load(dt, [&](std::string_view) { return model; }) == 1 && ds.shells()[0].dialog_scene);
    }
    // #1070 a faded mesh group (retail 0x3e3a20, land_art_ALT* at alpha 0.25): the main instance hides the group, the
    // faded one shows only the group's meshes that mesh_hidden shows; masks follow set_alt; alpha 1 = one instance.
    const uint32_t sc = set.shells()[0].component;
    set.set_mesh_alpha(sc, "rebel_faceplate", 0.25f);
    CHECK2(set.shells()[0].fade_alpha == 0.25f && set.shells()[0].mesh_hidden == m1);
    CHECK2((set.shells()[0].mask_main == std::vector<uint8_t>{1, 1, 1, 1, 1}) &&
           (set.shells()[0].mask_faded == std::vector<uint8_t>{1, 1, 1, 1, 0}));
    set.set_alt(sc, 0);
    CHECK2((set.shells()[0].mask_main == std::vector<uint8_t>{1, 1, 1, 0, 1}) &&
           (set.shells()[0].mask_faded == std::vector<uint8_t>{1, 1, 1, 1, 1}));
    set.set_mesh_alpha(sc, "rebel_faceplate", 1.0f);
    CHECK2(set.shells()[0].mask_main.empty() && set.shells()[0].mask_faded.empty());
    set.set_alt(sc, 1);
    HudLayout layout;
    set.apply(layout);
    for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}, std::pair{1280u, 1024u}}) {
        const HudCanvas cv = HudCanvas::make(w, h);
        layout.update(cv, t);
        const ComponentPlacement& p = layout.placement(static_cast<uint32_t>(t.find("s_select_00")));
        CHECK2(p.placed && p.from_bone && near2(p.center.x, -0.5f * cv.width + 380) && near2(p.center.y, -0.5f * cv.height + 93) &&
               near2(p.size.x, 50) && near2(p.size.y, 50));
        const ComponentPlacement& r = layout.placement(static_cast<uint32_t>(t.find("radar")));
        CHECK2(r.placed && near2(r.size.x, 175) && near2(r.rect_center.x, r.center.x));
    }
    set.set_visible(set.shells()[0].component, false);
    set.apply(layout);
    layout.update(HudCanvas::make(1024, 768), t);
    CHECK2(!layout.placement(static_cast<uint32_t>(t.find("radar"))).placed);
}

// #1038 (0x2fbc70's shell pick, 0x2f680 [H]): which points of a shell stop the world hover pick. A synthetic bar:
// - the faction faceplates (collision on, z -1), model x 0..1000, y 0..160;
// - the hidden tqueue00 placeholder (collision on, z +1, No_Hidden_Collision) over the faceplate's top edge;
// - the hidden s_select_00 placeholder (collision on, z +4) on the faceplate;
// - a light strip above the faceplate whose mesh has no collision.
void test_shell_pick() {
    auto m = std::make_shared<assets::ModelAsset>();
    m->name = "I_TACTICAL_CONTROLS.ALO";
    assets::Skeleton& sk = m->skeleton;
    auto bone = [&](const char* n, float x, float y, float z) {
        sk.names.emplace_back(n);
        sk.parents.push_back(sk.names.size() == 1 ? -1 : 0);
        sk.visible.push_back(1);
        sk.billboard_mode.push_back(0);
        assets::Mat3x4 l;
        l.m[0][3] = x;
        l.m[1][3] = y;
        l.m[2][3] = z;
        sk.bind_local.push_back(l);
    };
    bone("Root", 0, 0, 0);
    bone("Empire_Faceplate_ALT0", 500, 60, -1);
    bone("Rebel_Faceplate_ALT1", 500, 60, -1);
    bone("tqueue00", 300, 150, 1);
    bone("s_select_00", 380, 50, 4);
    bone("lights", 500, 190, 0);
    sk.finalize();
    // A quad (two triangles) from (x0, y0) to (x1, y1), in bone space.
    auto quad = [&](const char* n, uint32_t b, bool hidden, bool collision, float x0, float y0, float x1, float y1) {
        assets::MeshInfo mi;
        mi.name = n;
        mi.attach_bone = b;
        mi.hidden = hidden;
        mi.collision_enabled = collision;
        mi.first_submesh = static_cast<uint32_t>(m->submeshes.size());
        mi.submesh_count = 1;
        m->meshes.push_back(mi);
        assets::Submesh s;
        s.mesh = static_cast<uint32_t>(m->meshes.size() - 1);
        s.attach_bone = b;
        s.vertex_count = 4;
        s.vertices.assign(4u * assets::vertex_stride(assets::VertexLayout::Static), 0);
        const float xy[4][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
        for (size_t v = 0; v < 4; ++v) {
            const float pos[3] = {xy[v][0], xy[v][1], 0.0f};
            std::memcpy(s.vertices.data() + v * assets::vertex_stride(assets::VertexLayout::Static), pos, sizeof pos);
        }
        s.index_count = 6;
        const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
        s.indices.assign(reinterpret_cast<const uint8_t*>(idx), reinterpret_cast<const uint8_t*>(idx) + sizeof idx);
        m->submeshes.push_back(std::move(s));
    };
    quad("Empire_Faceplate_ALT0", 1, false, true, -500, -60, 500, 100);
    quad("Rebel_Faceplate_ALT1", 2, false, true, -500, -60, 500, 100);
    quad("tqueue00", 3, true, true, -27, -27, 27, 27);
    quad("s_select_00", 4, true, true, -25, -25, 25, 25);
    quad("lights", 5, false, false, -500, -20, 500, 20);
    const ComponentTable t = stage2_table();
    ShellSet set;
    set.load(t, [&](std::string_view) -> std::shared_ptr<const assets::ModelAsset> { return m; }, {}, nullptr);
    CHECK2(set.shells().size() == 1);
    if (set.shells().size() != 1) return;
    const uint32_t sc = set.shells()[0].component;
    // Model-space picks: the nearest collision mesh, the ALO hidden flag ignored, another faction's faceplate skipped.
    const ShellSet::Shell& sh = set.shells()[0];
    CHECK2(shell_mesh_at(sh, {100, 140}) == 0 && shell_mesh_at(sh, {300, 140}) == 2 && shell_mesh_at(sh, {380, 50}) == 3);
    CHECK2(shell_mesh_at(sh, {500, 190}) == -1 && shell_mesh_at(sh, {500, 400}) == -1 && shell_mesh_at(sh, {-5, 10}) == -1);
    HudLayout layout;
    set.apply(layout);
    for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}}) {
        const HudCanvas cv = HudCanvas::make(w, h);
        layout.update(cv, t);
        const Vec2f o = layout.shell_offset(sc);
        auto blocks = [&](float x, float y) { return shells_block_world(set, layout, t, {o.x + x, o.y + y}); };
        CHECK2(blocks(100, 140) && blocks(900, 10));  // the solid faceplate: generic_collision
        CHECK2(blocks(380, 50));                        // the slot placeholder s_select_00, hidden
        CHECK2(!blocks(300, 140));                      // tqueue00 (No_Hidden_Collision) in front of the faceplate
        CHECK2(!blocks(500, 190) && !blocks(500, 400)); // the light strip (no collision) and the world above the bar
    }
    const HudCanvas cv = HudCanvas::make(1024, 768);
    const Vec2f o = layout.shell_offset(sc);
    set.set_alt(sc, 1);  // the Rebel faceplate
    CHECK2(shells_block_world(set, layout, t, {o.x + 100, o.y + 140}));
    set.set_alt(sc, 2);  // no faceplate of that faction
    CHECK2(!shells_block_world(set, layout, t, {o.x + 100, o.y + 140}) && shells_block_world(set, layout, t, {o.x + 380, o.y + 50}));
    set.set_alt(sc, 0);
    set.set_visible(sc, false);  // a hidden shell picks nothing
    set.apply(layout);
    layout.update(cv, t);
    CHECK2(!shells_block_world(set, layout, t, {o.x + 100, o.y + 140}));
}

#ifdef ALAMO_UI_HAVE_VFS
void test_real_shell() {
    const char* root = std::getenv("ALAMO_FOC_DATA");
    if (!root || !*root) {
        std::printf("real shell: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK2(files != nullptr);
    if (!files) return;
    ComponentTable table;
    CHECK2(table.load(*files, &err));
    ShellSet set;
    std::vector<std::string> missing;
    const std::string names[] = {"i_main_skirmish", "i_main_reinforce", "i_main_commandbar"};
    const auto load_alo = [&](std::string_view name) -> std::shared_ptr<const assets::ModelAsset> {
        auto m = std::make_shared<assets::ModelAsset>();
        std::string e;
        if (!assets::load_model(*files, name, *m, &e)) return nullptr;
        return m;
    };
    set.load(table, load_alo, names, &missing);
    for (const std::string& m : missing) std::printf("real shell: missing %s\n", m.c_str());
    CHECK2(set.shells().size() == 3);
    const ShellSet::Shell* tac = set.find(static_cast<uint32_t>(table.find("i_main_skirmish")));
    CHECK2(tac != nullptr);
    if (!tac) return;
    // Model-space convention (the stage-1 [port] assumption corrected): canvas units, +Y up, origin bottom-left.
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    uint32_t alts[3] = {};
    for (const ShellBone& b : tac->info.bones) {
        minx = std::min(minx, b.x);
        maxx = std::max(maxx, b.x);
        miny = std::min(miny, b.y);
        maxy = std::max(maxy, b.y);
    }
    for (const ShellMesh& m : tac->info.meshes)
        if (m.alt >= 0 && m.alt < 3 && !m.hidden) ++alts[m.alt];
    std::printf("real i_tactical_controls.alo: %zu bones, %zu meshes, bones x %.1f..%.1f y %.1f..%.1f, ALT meshes %u/%u/%u\n",
                tac->info.bones.size(), tac->info.meshes.size(), minx, maxx, miny, maxy, alts[0], alts[1], alts[2]);
    CHECK2(tac->info.bones.size() >= 150 && minx >= -1.0f && maxx <= 1100.0f && miny >= -150.0f && maxy <= 768.0f);
    CHECK2(alts[0] >= 1 && alts[1] >= 1 && alts[2] >= 1);
    // FIXPASS_GALACTIC §4.2 / capture C2: the bottom-left advisor bones, model units from the bottom-left corner.
    for (const ShellBone& b : tac->info.bones) {
        const auto is = [&b](const char* n) { return _stricmp(b.name.c_str(), n) == 0; };
        if (is("Movie_tactical") || is("b_droid_help_tactical") || is("Text_Planet_tactical") || is("Text_Tactical_Tech") ||
            is("Text_Planetary_Pop"))
            std::printf("real advisor bone %s (%.1f, %.1f) mesh half %.1f x %.1f, rect centre +%.1f +%.1f\n", b.name.c_str(),
                        static_cast<double>(b.x), static_cast<double>(b.y), static_cast<double>(b.half_size.x),
                        static_cast<double>(b.half_size.y), static_cast<double>(b.rect_center.x),
                        static_cast<double>(b.rect_center.y));
        if (is("Movie_tactical")) CHECK2(near2(b.x, 50, 1.0f) && near2(b.y, 288, 1.0f));
        if (is("b_droid_help_tactical")) CHECK2(near2(b.x, 19, 1.0f) && near2(b.y, 255, 1.0f));
        if (is("Text_Planet_tactical")) CHECK2(near2(b.x, 179, 1.0f) && near2(b.y, 239, 1.0f));
    }
    // FIXPASS_GALACTIC §4.2 / capture C2: Movie_galactic on the galactic bar.
    if (const ShellSet::Shell* gal = set.find(static_cast<uint32_t>(table.find("i_main_commandbar")))) {
        bool movie_bone = false;
        for (const ShellBone& b : gal->info.bones)
            if (_stricmp(b.name.c_str(), "Movie_galactic") == 0) {
                std::printf("real advisor bone %s (%.1f, %.1f)\n", b.name.c_str(), static_cast<double>(b.x), static_cast<double>(b.y));
                movie_bone = near2(b.x, 51, 1.0f) && near2(b.y, 288, 1.0f);
            }
        CHECK2(movie_bone);
    }
    // #1038: the shell pick on the shipped bar (Empire faceplate, alt 0): the hidden slot and queue placeholders, then the
    // faceplate where they are not; above the bar, nothing.
    {
        auto mesh_name = [&](float x, float y) {
            const int32_t m = shell_mesh_at(*tac, {x, y});
            return m >= 0 ? tac->model->meshes[static_cast<size_t>(m)].name : std::string("-");
        };
        for (const ShellBone& b : tac->info.bones)
            if (_stricmp(b.name.c_str(), "s_select_00") == 0 || _stricmp(b.name.c_str(), "tqueue00") == 0) {
                const std::string n = mesh_name(b.x + b.rect_center.x, b.y + b.rect_center.y);
                std::printf("real shell pick at %s: %s\n", b.name.c_str(), n.c_str());
                CHECK2(_stricmp(n.c_str(), b.name.c_str()) == 0);
            }
        for (const auto [x, y] : {std::pair{512.0f, 10.0f}, std::pair{700.0f, 40.0f}, std::pair{512.0f, 400.0f}})
            std::printf("real shell pick at (%.0f, %.0f): %s\n", static_cast<double>(x), static_cast<double>(y), mesh_name(x, y).c_str());
        CHECK2(mesh_name(512.0f, 10.0f) == "Empire_Faceplate_ALT0" && mesh_name(512.0f, 400.0f) == "-");
    }
    for (const char* n : {"Text_Planet_tactical", "Text_Tactical_Tech", "Text_Planetary_Pop"})
        if (const int32_t ci = table.find(n); ci >= 0) {
            const CommandBarComponent& c = table[static_cast<size_t>(ci)];
            std::printf("real planet panel %s: font %s %.1f pt, Max_Text_Width %.1f, offset %.1f %.1f, justified %d\n", n,
                        c.font_name.c_str(), static_cast<double>(c.font_point_size), static_cast<double>(c.max_text_width),
                        static_cast<double>(c.text_offset.x), static_cast<double>(c.text_offset.y), c.right_justified ? 1 : 0);
        }
    HudLayout layout;
    set.apply(layout);
    for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}}) {
        const HudCanvas cv = HudCanvas::make(w, h);
        layout.update(cv, table);
        const ComponentPlacement& s0 = layout.placement(static_cast<uint32_t>(table.find("s_select_00")));
        const ComponentPlacement& rd = layout.placement(static_cast<uint32_t>(table.find("radar")));
        const ComponentPlacement& r0 = layout.placement(static_cast<uint32_t>(table.find("r_0000")));
        std::printf("real layout %ux%u: s_select_00 (%.1f, %.1f) %gx%g, radar (%.1f, %.1f) %gx%g, r_0000 (%.1f, %.1f)\n", w, h,
                    s0.center.x, s0.center.y, s0.size.x, s0.size.y, rd.center.x, rd.center.y, rd.size.x, rd.size.y, r0.center.x,
                    r0.center.y);
        CHECK2(s0.placed && s0.from_bone && near2(s0.size.x, 50) && s0.center.y < -0.5f * cv.height + 120.0f);
        CHECK2(rd.placed && near2(rd.size.x, 175, 1.0f) && rd.center.x < -0.5f * cv.width + 120.0f);
        // Land reinforcement window (#1485, 0x2e5580): top-left anchored at (-w/2, h/2 - 100).
        CHECK2(r0.placed && r0.center.y > 0.5f * cv.height - 180.0f && r0.center.y < 0.5f * cv.height - 100.0f &&
               r0.center.x < -0.5f * cv.width + 60.0f);
    }
    // #597: the Classic fleet cohesion line clear of the planet panel's name, tech and population texts with the real
    // shell, components, master text and system fonts (100 % UI scale), whole and squeezed no narrower than
    // kCohesionMinWidthScale.
    {
        ShellSet tac_set;
        const std::string tac_name[] = {"i_main_skirmish"};
        tac_set.load(table, load_alo, tac_name, nullptr);
        CHECK2(tac_set.shells().size() == 1);
        TextDatabase text;
        CHECK2(load_master_text(*files, "ENGLISH", text));
        TextureAtlas atlas;
        atlas.texture_width = atlas.texture_height = 64;
        auto raster = make_system_rasterizer();
        FontCache fonts(*raster);
        TacticalHud hud;
        hud.init(table, atlas, fonts, &text);
        if (!tac_set.shells().empty()) {
            tac_set.set_alt(tac_set.shells()[0].component, 0);
            tac_set.set_visible(tac_set.shells()[0].component, true);
            tac_set.apply(hud.layout());
        }
        const CommandBarComponent& name_c = table[static_cast<size_t>(table.find("Text_Planet_tactical"))];
        TacticalHudFrame fr;
        fr.planet_name = U"Kuat";
        fr.tech = 3;
        fr.pop = 13;
        fr.pop_cap = 20;
        for (const char32_t* cohesion : {U"Fleet cohesion: Loose (O)", U"Fleet cohesion: Tight (O)"})
            for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}, std::pair{2000u, 1125u}, std::pair{2560u, 1440u},
                                std::pair{3840u, 2160u}}) {
                hud.resize(w, h);
                fr.cohesion_text = cohesion;
                const hud_test::PlanetPanelTexts p = hud_test::planet_panel_texts(hud, fr);
                HudTextStyle st;
                st.font = fonts.component_font(name_c.font_name, name_c.font_point_size, FontUse::Text, hud.canvas().font_height());
                st.outline = name_c.text_outline;
                st.align = TextAlign::Center;
                HudDrawList solo;
                add_text_block(solo, 0, HudList::Text, fonts, hud.canvas(), fr.cohesion_text, {0.0f, 0.0f}, 0.0f, st);
                const hud_test::TextRect natural = hud_test::added_text(hud_test::text_boxes(solo), {});
                const float hw = 0.5f * hud.canvas().width, hh = 0.5f * hud.canvas().height;
                std::printf("real cohesion %ux%u: line %.1f..%.1f x %.1f..%.1f (natural width %.1f), name y %.1f..%.1f, tech y "
                            "%.1f..%.1f, pop y %.1f..%.1f (from the bottom-left corner)\n",
                            w, h, p.cohesion.x0 + hw, p.cohesion.x1 + hw, p.cohesion.y0 + hh, p.cohesion.y1 + hh, natural.width(),
                            p.name.y0 + hh, p.name.y1 + hh, p.tech.y0 + hh, p.tech.y1 + hh, p.pop.y0 + hh, p.pop.y1 + hh);
                CHECK2(!p.name.empty() && !p.tech.empty() && !p.pop.empty() && !p.cohesion.empty());
                CHECK2(!p.cohesion.intersects(p.name) && !p.cohesion.intersects(p.tech) && !p.cohesion.intersects(p.pop));
                CHECK2(p.cohesion.quads == natural.quads && p.cohesion.height() < 1.5f * natural.height());
                CHECK2(p.cohesion.width() >= kCohesionMinWidthScale * natural.width() - 0.5f);
                CHECK2(p.cohesion.x0 > -hw && p.cohesion.y1 < hh && p.empty_digest_kept);
                // Clear of the advisor droid's help button and under the advisor movie (its bone is the bottom-left corner).
                const ComponentPlacement& help = hud.layout().placement(static_cast<uint32_t>(table.find("b_droid_help_tactical")));
                const ComponentPlacement& movie = hud.layout().placement(static_cast<uint32_t>(table.find("Movie_tactical")));
                CHECK2(help.placed && movie.placed);
                // #1094: over the planet panel's top frame. i_main_skirmish draws the frame's top edge about 267 canvas
                // units over the bottom edge (measured on the 1280 x 720 skirmish smoke: native y 470). The shell's
                // collision mesh reaches higher (about 285), so it is no guide to the visible edge.
                CHECK2(p.cohesion.y0 + hh >= kPanelFrameTop);
                CHECK2(p.cohesion.x0 > help.rect_center.x + 0.5f * help.size.x || p.cohesion.y1 < help.rect_center.y - 0.5f * help.size.y);
                CHECK2(p.cohesion.y1 < movie.center.y);
            }
    }
}

// #598: the same as test_tactical_fleet_tabs_fallback on the shipped CommandBarComponents.xml, MT_CommandBar atlas and
// i_tactical_controls.alo bones.
void test_real_shell_fleet_tabs() {
    const char* root = std::getenv("ALAMO_FOC_DATA");
    if (!root || !*root) {
        std::printf("real shell fleet tabs: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK2(files != nullptr);
    if (!files) return;
    ComponentTable table;
    CHECK2(table.load(*files, &err));
    TextureAtlas atlas;
    std::vector<uint8_t> mtd;
    CHECK2(files->read("Data\\Art\\Textures\\MT_CommandBar.mtd", mtd) && atlas.parse(mtd, &err));
    atlas.add({"i_icon_unit.tga", 0, 0, 30, 30, true});
    ShellSet set;
    std::vector<std::string> missing;
    const std::string names[] = {"i_main_skirmish"};
    set.load(
        table,
        [&](std::string_view name) -> std::shared_ptr<const assets::ModelAsset> {
            auto m = std::make_shared<assets::ModelAsset>();
            std::string e;
            if (!assets::load_model(*files, name, *m, &e)) return nullptr;
            return m;
        },
        names, &missing);
    CHECK2(set.shells().size() == 1 && missing.empty());
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(table, atlas, fonts);
    set.apply(hud.layout());
    for (auto [w, h] : {std::pair{1024u, 768u}, std::pair{1920u, 1080u}, std::pair{2000u, 1125u}}) {
        hud.resize(w, h);
        FleetTabScene s = fleet_tab_scene(w, h);
        s.frame.shells_loaded = true;
        s.frame.faction_alt = 1;
        TacticalHudFrame off = s.frame;
        off.fleet_groups = {};
        hud.build(off, s.units, s.types);
        const uint64_t retail = hud.draw_list().digest();
        hud.build(s.frame, s.units, s.types);  // fleet groups off: the feed changes nothing
        CHECK2(hud.draw_list().digest() == retail && hud.stats().fleet_tabs == 0);
        s.frame.fleet_groups_on = true;
        hud.build(s.frame, s.units, s.types);
        std::printf("real shell fleet tabs %ux%u: %u tabs, %u ability buttons\n", w, h, hud.stats().fleet_tabs,
                    hud.stats().ability_buttons);
        CHECK2(hud.stats().ability_buttons == 2 && hud.stats().fleet_tabs == 2);
        CHECK2(check_fleet_targets_on_top(hud, "real shell") == 4);
        CHECK2(check_abilities_on_top(hud, table, "real shell") == 2);
    }
}
#endif
#endif

// ------------------------------------------------------------------------------------------- hotkeys
uint16_t slot_of(const char* name) { return static_cast<uint16_t>(hotkey_slot(name)); }

constexpr uint16_t kOem4 = 0xDB, kOemPeriod = 0xBE, kOemPlus = 0xBB;  // [ . =

void test_hotkeys() {
    const auto slots = hotkey_slots();
    bool names_ok = true;
    for (uint16_t i = 0; i < kHotkeySlots; ++i) {
        names_ok = names_ok && slots[i].name != nullptr && hotkey_slot(slots[i].name) == i;
    }
    CHECK2(names_ok);
    HotkeyTable t;
    CHECK2(t.binding(0) == (HotkeyBinding{'1', HotkeyMod::None}) && t.binding(9) == (HotkeyBinding{'0', HotkeyMod::None}));
    CHECK2(t.binding(hk::kSelectAll) == (HotkeyBinding{'Y', HotkeyMod::Ctrl}) && t.binding(hk::kStop) == (HotkeyBinding{'H', HotkeyMod::None}));  // [port: Gabriel] S -> H
    CHECK2(t.binding(123) == (HotkeyBinding{'1', HotkeyMod::Ctrl}) && t.binding(142) == (HotkeyBinding{'0', HotkeyMod::Shift}) &&
           t.binding(152) == (HotkeyBinding{'0', HotkeyMod::Alt}));
    CHECK2(t.binding(hk::kScrollUp).key == 'W' && t.binding(hk::kYawLeft).key == vk::kLeft && t.binding(hk::kScreenshot).key == 0x7B && t.binding(slot_of("Ability_HomeOne")).key == 0xBA);
    CHECK2(hotkey_slot("Stop") == 16 && hotkey_slot("Ability_ProximityMines") == 45 && hotkey_slot("Ability_FullSalvo") == 65 &&
           hotkey_slot("TogglePlayerList") == 89 && hotkey_slot("Ability_FoCSensorJamming") == 122);
    CHECK2(hotkey_group(0) == 1 && hotkey_group(9) == 0 && hotkey_group(124) == 2 && hotkey_group(142) == 0 && hotkey_group(10) == -1);
    // Rebinding the recall key moves the derived slots and frees the keys they now use.
    t.bind(0, {'Z', HotkeyMod::None});
    CHECK2(t.binding(123) == (HotkeyBinding{'Z', HotkeyMod::Ctrl}) && t.binding(133) == (HotkeyBinding{'Z', HotkeyMod::Shift}) &&
           t.binding(143) == (HotkeyBinding{'Z', HotkeyMod::Alt}));
    CHECK2(t.binding(slot_of("Ability_SpreadOut")).key == -1 && t.binding(slot_of("Ability_BuzzDroids")).key == -1 &&
           t.binding(slot_of("Ability_TargetedInvulnerability")).key == -1);
    t.bind(hk::kStop, {'G', HotkeyMod::None});  // takes G from Guard
    CHECK2(t.binding(hk::kGuard).key == -1 && t.binding(hk::kStop).key == 'G');
    // Profile round trip.
    HotkeyProfile prof;
    t.save(prof);
    CHECK2(prof.at("KeySettingsCount") == kHotkeySlots && prof.at("KeySettingKeycode0") == 'Z' && prof.at("KeySettingModifier123") == 2 &&
           prof.at("KeySettingKeycode14") == -1);
    HotkeyTable u;
    CHECK2(u.load(prof));
    bool same = true;
    for (uint16_t i = 0; i < kHotkeySlots; ++i) same = same && u.binding(i) == t.binding(i);
    CHECK2(same);
    HotkeyProfile partial{{"KeySettingsCount", 1}, {"KeySettingKeycode0", 'P'}, {"KeySettingModifier0", 7}};
    HotkeyTable p;
    CHECK2(p.load(partial) && p.binding(0) == (HotkeyBinding{'P', HotkeyMod::None}) && p.binding(1).key == '2');
    CHECK2(!p.load(HotkeyProfile{}));
    // Exact modifier matching.
    HotkeyTable d;
    std::vector<uint16_t> fired;
    d.pressed(keys_frame({'S'}), fired);
    CHECK2(fired == (std::vector<uint16_t>{hk::kScrollDown}));  // [port: Gabriel] S scrolls
    d.pressed(keys_frame({kOem4}, true), fired);
    CHECK2(fired == (std::vector<uint16_t>{static_cast<uint16_t>(hotkey_slot("Ability_SpaceSelfDestruct"))}));
    d.pressed(keys_frame({'S'}, true), fired);  // [port: Gabriel] W A S D only move the camera
    CHECK2(fired.empty());
    d.pressed(keys_frame({kOemPeriod}, false, true), fired);
    CHECK2(fired == (std::vector<uint16_t>{static_cast<uint16_t>(hotkey_slot("Ability_StimPack"))}));
    d.pressed(keys_frame({kOemPlus}, false, false, true), fired);
    CHECK2(fired == (std::vector<uint16_t>{static_cast<uint16_t>(hotkey_slot("Ability_ForceSight"))}));
    // legacy docs/re/P1_CAMERA_INPUT.md §6: a modified slot fires when its modifier is held, others ignored; the first match wins.
    d.pressed(keys_frame({kOemPeriod}, true, true), fired);  // Shift+Ctrl+. -> Ctrl+. (stim pack)
    CHECK2(fired == (std::vector<uint16_t>{static_cast<uint16_t>(hotkey_slot("Ability_StimPack"))}));
    d.pressed(keys_frame({'1'}, true, true), fired);  // Shift+Ctrl+1 -> assign (slot 123 before add 133)
    CHECK2(fired == (std::vector<uint16_t>{hk::kAssignBase}));
    d.pressed(keys_frame({'H'}, true), fired);  // Shift+H: Hunt, never the unmodified Stop
    CHECK2(fired == (std::vector<uint16_t>{static_cast<uint16_t>(hotkey_slot("Ability_Hunt"))}));
    // Dispatch: control groups (recall / Ctrl assign / Shift add), double recall camera jump, stop needs a selection.
    HotkeyDispatcher disp;
    std::vector<commands::EventData> cmds;
    std::vector<HotkeyEvent> evs;
    const uint32_t sel[2] = {5, 9};
    disp.update(keys_frame({'1'}), d, sel, 10.0, cmds, evs);
    CHECK2(cmds.size() == 1 && cmds[0] == commands::ev::control_group(1, false) && evs.empty());
    disp.update(keys_frame({'1'}), d, sel, 10.6, cmds, evs);
    CHECK2(cmds.size() == 2 && evs.size() == 1 && evs[0].camera_jump && evs[0].group == 1);
    disp.update(keys_frame({'3'}, false, true), d, sel, 12.0, cmds, evs);
    disp.update(keys_frame({'0'}, true), d, sel, 12.1, cmds, evs);
    CHECK2(cmds.size() == 4 && cmds[2] == commands::ev::control_group(3, true, false) && cmds[3] == commands::ev::control_group(0, true, true));
    disp.update(keys_frame({'H'}), d, {}, 13.0, cmds, evs);
    CHECK2(cmds.size() == 4);
    disp.update(keys_frame({'H'}), d, sel, 13.1, cmds, evs);
    disp.update(keys_frame({'Y'}, false, true), d, sel, 13.2, cmds, evs);
    disp.update(keys_frame({'E'}), d, sel, 13.3, cmds, evs);
    CHECK2(cmds.size() == 7 && cmds[4] == commands::ev::stop() && cmds[5] == commands::ev::select_all() && cmds[6] == commands::ev::retreat(true));
    const size_t e0 = evs.size();
    disp.update(keys_frame({'G'}), d, sel, 14.0, cmds, evs);
    disp.update(keys_frame({'K'}, false, false, true), d, sel, 14.1, cmds, evs);
    CHECK2(evs.size() == e0 + 2 && evs[e0].slot == hk::kGuard && evs[e0 + 1].kind == HotkeyKind::Ability &&
           evs[e0 + 1].slot == hotkey_slot("Ability_LuckyShot"));
    // [port] fleet groups: N / U / Y do nothing while off; on, they send the fleet group commands for a non-empty selection
    // (Y locks unless the selection's groups are all locked, then unlocks).
    {
        HotkeyDispatcher fd;
        std::vector<commands::EventData> fc;
        std::vector<HotkeyEvent> fe;
        fd.update(keys_frame({'N'}), d, sel, 20.0, fc, fe);
        CHECK2(fc.empty() && fe.empty());
        fd.set_fleet_groups(true, false);
        fd.update(keys_frame({'N'}), d, {}, 20.1, fc, fe);
        CHECK2(fc.empty());
        fd.update(keys_frame({'N'}), d, sel, 20.2, fc, fe);
        fd.update(keys_frame({'U'}), d, sel, 20.3, fc, fe);
        fd.update(keys_frame({'Y'}), d, sel, 20.4, fc, fe);
        fd.set_fleet_groups(true, true);
        fd.update(keys_frame({'Y'}), d, sel, 20.5, fc, fe);
        const auto fg = [](commands::FleetGroupOp o, bool locked) {
            commands::FleetGroupCommand c;
            c.op = o;
            c.locked = locked;
            return commands::fleet_group_event(c);
        };
        using FO = commands::FleetGroupOp;
        CHECK2(fc.size() == 4 && fc[0] == fg(FO::Create, true) && fc[1] == fg(FO::Dissolve, true) && fc[2] == fg(FO::SetLock, true) &&
               fc[3] == fg(FO::SetLock, false) && fe.empty());
    }
    // #1056 (overlay key-down 0x44b3a0 [H]): while the story's Lock_Controls byte holds, every key but Esc is eaten before
    // the hotkey dispatch: no control group, no Stop, no Guard (and no QuickSave). A swallowed recall is not remembered.
    {
        HotkeyDispatcher ld;
        std::vector<commands::EventData> lc;
        std::vector<HotkeyEvent> le;
        ld.set_keys_swallowed(true);
        CHECK2(ld.keys_swallowed());
        ld.update(keys_frame({'1'}), d, sel, 30.0, lc, le);
        ld.update(keys_frame({'H'}), d, sel, 30.1, lc, le);
        ld.update(keys_frame({'G'}), d, sel, 30.2, lc, le);
        CHECK2(lc.empty() && le.empty());
        ld.set_keys_swallowed(false);
        ld.update(keys_frame({'1'}), d, sel, 30.3, lc, le);  // the first recall since the lock: no camera jump
        ld.update(keys_frame({'G'}), d, sel, 30.4, lc, le);
        CHECK2(lc.size() == 1 && lc[0] == commands::ev::control_group(1, false) && le.size() == 1 && le[0].slot == hk::kGuard);
    }
    // P1 Bindings follow the table.
    Bindings b;
    t.apply_to_bindings(b);
    CHECK2(b.binding(Action::Stop, 0).key == 'G' && b.binding(Action::Stop, 0).mods == kModNone);
    CHECK2(b.binding(Action::ControlGroup1, 0).key == 'Z' && b.binding(Action::SelectAll, 0).mods == kModCtrl &&
           b.binding(Action::ScrollUp, 0).mods == kModAny && b.binding(Action::ScrollUp, 0).key == 'W');
    // OrderTranslator leaves the keyboard to the dispatcher: the SelectAll key emits nothing.
    OrderTranslator ot;
    OrderContext ctx;
    ot.update(keys_frame({'Y'}, false, true), Bindings{}, ctx);
    CHECK2(ot.pending().empty());
}

// ------------------------------------------------------------------------------------------- text wrap
void test_wrap() {
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    const int32_t f = fonts.font("EmpireAtWar-Medium", 9, 768);  // 15 px em, 9 px advance
    CHECK2(fonts.measure(f, U"a") == 9);
    CHECK2(wrap_text(fonts, f, U"aaa bbb ccc", 70) == (std::vector<std::u32string>{U"aaa bbb", U"ccc"}));
    CHECK2(wrap_text(fonts, f, U"aaa bbb ccc", 0) == (std::vector<std::u32string>{U"aaa bbb ccc"}));
    CHECK2(wrap_text(fonts, f, U"abcdefghij", 40) == (std::vector<std::u32string>{U"abcd", U"efgh", U"ij"}));
    CHECK2(wrap_columns(U"aaa bbb ccc", 9) == U"aaa bbb\nccc" && wrap_columns(U"aaa bbb ccc", 8) == U"aaa\nbbb ccc");  // shorter than the limit
    CHECK2(wrap_columns(U"aaa bbb", 8) == U"aaa bbb" && wrap_columns(U"abcdefgh", 4) == U"abc\ndef\ngh");
    CHECK2(wrap_columns(U"ab cd\nef gh ij", 6) == U"ab cd\nef\ngh ij");  // a space on the limit breaks before its word, as retail
    CHECK2(wrap_columns(U"A small escort of STATS =====================", 56) == U"A small escort of STATS =====================");
    CHECK2(wrap_text(fonts, f, U"ab\ncd ef", 1000) == (std::vector<std::u32string>{U"ab", U"cd ef"}));
    CHECK2(wrap_text(fonts, f, U"aa   bb", 30) == (std::vector<std::u32string>{U"aa", U"bb"}));
    const HudCanvas c800 = HudCanvas::make(800, 600), c1024 = HudCanvas::make(1024, 768);
    CHECK2(near2(wrap_width_px(c800, 128), 95.0f) && near2(wrap_width_px(c1024, 110), 110.0f) && wrap_width_px(c1024, 0) == 0.0f);
    HudDrawList dl;
    HudTextStyle st;
    st.font = f;
    const TextBlock tb = add_text_block(dl, 3, HudList::Text, fonts, c1024, U"aaa bbb ccc", {0, 0}, 70, st);
    CHECK2(tb.lines == 2 && near2(tb.width, 63) && dl.items(3, HudList::Text).size() == 9);
    const TextBlock mb = measure_text_block(fonts, c1024, U"aaa bbb ccc", 70, st);
    CHECK2(mb.lines == 2 && near2(mb.height, tb.height));
}

// ledger: verifies CommandBarComponent.Offset_Render
void test_offset_render_lines() {
    // docs/re/OFFSET_RENDER.md: retail draws a text with line breaks as clones of the component, line k at render offset
    // (0, k x line height); 0x34e280 / 0x34f1b0 add that offset only with Offset_Render [H]. bm_text_steal (FoC True)
    // stacks its lines; a component without the flag draws every line on the first.
    static const char* kXml = R"(<?xml version="1.0"?>
<CommandBarComponents>
  <CommandBarComponent Name="bm_text_steal"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
    <Font_Point_Size>9</Font_Point_Size><Offset_Render>True</Offset_Render><Base_Layer>7</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="text_flat"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
    <Font_Point_Size>9</Font_Point_Size><Offset_Render>False</Offset_Render><Base_Layer>7</Base_Layer></CommandBarComponent>
  <CommandBarComponent Name="text_unset"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
    <Font_Point_Size>9</Font_Point_Size><Base_Layer>7</Base_Layer></CommandBarComponent>
</CommandBarComponents>)";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kXml), "offset_render.xml");
    CHECK2(doc.ok());
    if (!doc.ok()) return;
    t.parse(doc.root());
    CHECK2(t.get("bm_text_steal") && t.get("bm_text_steal")->offset_render && !t.get("text_flat")->offset_render &&
           !t.get("text_unset")->offset_render);
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    const HudCanvas cv = HudCanvas::make(1024, 768);
    HudButtons b;
    b.bind(t);
    // The distinct glyph-row centres (canvas Y) of the drawn text.
    const auto rows = [&](const char* name) {
        const auto c = static_cast<uint32_t>(t.find(name));
        b.state(c).text = U"ab\ncd\nef";
        HudDrawList dl;
        b.draw(dl, atlas, &fonts, cv, c, {0, 0}, {}, 1, 1.0);
        std::vector<float> ys;
        for (const HudQuad& q : dl.items(7, HudList::Text)) {
            const float y = 0.5f * (q.min.y + q.max.y);
            if (std::none_of(ys.begin(), ys.end(), [&](float v) { return std::fabs(v - y) < 0.5f; })) ys.push_back(y);
        }
        std::sort(ys.begin(), ys.end());
        return std::make_pair(ys, dl.items(7, HudList::Text).size());
    };
    const auto [stacked, n_stacked] = rows("bm_text_steal");
    const auto [flat, n_flat] = rows("text_flat");
    const auto [unset, n_unset] = rows("text_unset");
    CHECK2(n_stacked == 6 && n_flat == 6 && n_unset == 6);  // two glyphs per line, every line drawn
    CHECK2(stacked.size() == 3 && flat.size() == 1 && unset.size() == 1);
    if (stacked.size() == 3) CHECK2(std::fabs((stacked[2] - stacked[1]) - (stacked[1] - stacked[0])) < 0.01f && stacked[1] > stacked[0]);
    if (stacked.size() == 3 && flat.size() == 1) CHECK2(std::fabs(stacked[2] - flat[0]) < 0.01f);  // line 0 at the anchor
}

// ------------------------------------------------------------------------------------------- buttons
void test_command_bar() {
    const ComponentTable t = stage2_table();
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    const int32_t opt = t.find("b_option_t");
    const auto index = static_cast<uint32_t>(opt);
    for (auto mode : {CommandBar::Mode::Tactical, CommandBar::Mode::Galactic}) {
        CommandBar bar(mode);
        bar.bind(t, atlas, fonts, nullptr);
        bar.layout().set_fallback(index, {0, 0});
        bar.layout().set_shell_bones(index, {ShellBone{}});
        bar.buttons().state(index).script_visible = 1;
        bar.set_shell(opt, false);
        bar.update_layout();
        CHECK2(bar.layout().shell_active(index) == (mode == CommandBar::Mode::Galactic));
        CHECK2(bar.draw_components(1, 1.0) > 0);
        CHECK2(!bar.draw_list().items(0, HudList::Alpha).empty());
        CHECK2(bar.hit_test(512, 384) == opt);
        std::vector<ButtonClick> clicks;
        bar.buttons().update(opt, {}, false, false, 1.0, clicks);
        CHECK2(bar.draw_tooltip(4.0, {512, 384}, 1));
        CHECK2(!bar.draw_list().items(10, HudList::Text).empty());
        CHECK2(bar.tooltip().active() && bar.tooltip().component() == opt);
        bar.clear_frame();
        bar.buttons().state(index).hidden = true;
        bar.draw_components(1, 4.0);
        CHECK2(bar.hit_test(512, 384) < 0);
    }
}

void test_buttons() {
    const ComponentTable t = stage2_table();
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    const HudCanvas cv = HudCanvas::make(1024, 768);
    HudButtons b;
    b.bind(t);
    std::vector<std::string> sfx;
    b.set_sfx_hook([&](std::string_view e, int32_t) { sfx.emplace_back(e); });
    const auto opt = static_cast<uint32_t>(t.find("b_option_t"));
    const auto hidden = static_cast<uint32_t>(t.find("b_hidden_t"));
    CHECK2(b.visual(opt) == ButtonVisual::Normal && b.state(hidden).hidden && !b.state(opt).hidden);
    std::vector<ButtonClick> clicks;
    b.update(static_cast<int32_t>(opt), {}, false, false, 1.0, clicks);
    b.update(static_cast<int32_t>(opt), {}, false, false, 1.1, clicks);  // no second hover SFX
    CHECK2(sfx == (std::vector<std::string>{"GUI_Highlight_Mouse_Over"}) && b.visual(opt) == ButtonVisual::MouseOver);
    // Full-art mouse-over replaces the icon: still one icon quad.
    HudDrawList dl;
    b.draw(dl, atlas, &fonts, cv, opt, {0, 0}, {}, 1, 1.1);
    CHECK2(dl.items(0, HudList::Alpha).size() == 1 && near2(dl.items(0, HudList::Alpha)[0].uv0.x, 130.0f / 256.0f));
    const HudPointerEvent press{HudPointerEvent::Kind::Press, Button::Left, static_cast<int32_t>(opt), 5, 5};
    b.update(static_cast<int32_t>(opt), std::span<const HudPointerEvent>(&press, 1), false, false, 1.2, clicks);
    CHECK2(b.visual(opt) == ButtonVisual::Pressed && b.pressed() == static_cast<int32_t>(opt));
    const HudPointerEvent rel[2] = {{HudPointerEvent::Kind::Release, Button::Left, static_cast<int32_t>(opt), 5, 5},
                                    {HudPointerEvent::Kind::Click, Button::Left, static_cast<int32_t>(opt), 5, 5}};
    b.update(static_cast<int32_t>(opt), rel, true, false, 1.3, clicks);
    CHECK2(clicks.size() == 1 && clicks[0].component == static_cast<int32_t>(opt) && clicks[0].shift && b.state(opt).selected &&
           b.visual(opt) == ButtonVisual::Selected && sfx.size() == 2 && sfx[1] == "GUI_Button_Press_2_SFX");
    // Disabled: click swallowed, darkened icon replaced by the disabled art.
    b.state(opt).disabled = true;
    b.update(static_cast<int32_t>(opt), std::span<const HudPointerEvent>(&rel[1], 1), false, false, 1.4, clicks);
    CHECK2(clicks.size() == 1 && b.visual(opt) == ButtonVisual::Disabled);
    {  // TR's GC menu: a click on a Tab of a Group selects it and clears the group's other tabs; a lone tab and a
       // non-tab member of the group are left alone.
        ComponentTable tt;
        const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(R"(<Root>
<CommandBarComponent Name="d_easy"><Type>TextButton</Type><Tab>True</Tab><Group>Difficulty</Group></CommandBarComponent>
<CommandBarComponent Name="d_med"><Type>TextButton</Type><Tab>True</Tab><Group>Difficulty</Group></CommandBarComponent>
<CommandBarComponent Name="d_other"><Type>TextButton</Type><Group>Difficulty</Group></CommandBarComponent>
<CommandBarComponent Name="lone"><Type>Button</Type><Tab>True</Tab><Group>Lone</Group></CommandBarComponent>
</Root>)"), "tabs.xml");
        CHECK2(doc.ok());
        if (doc.ok()) tt.parse(doc.root());
        HudButtons tb;
        tb.bind(tt);
        const auto easy = static_cast<uint32_t>(tt.find("d_easy")), med = static_cast<uint32_t>(tt.find("d_med"));
        const auto other = static_cast<uint32_t>(tt.find("d_other")), lone = static_cast<uint32_t>(tt.find("lone"));
        tb.state(other).selected = true;
        std::vector<ButtonClick> tc;
        const auto click = [&](uint32_t comp) {
            const HudPointerEvent ev{HudPointerEvent::Kind::Click, Button::Left, static_cast<int32_t>(comp), 0, 0};
            tb.update(-1, std::span<const HudPointerEvent>(&ev, 1), false, false, 2.0, tc);
        };
        click(med);
        CHECK2(tb.state(med).selected && !tb.state(easy).selected && tb.state(other).selected && tc.size() == 1);
        click(easy);
        CHECK2(tb.state(easy).selected && !tb.state(med).selected);
        click(easy);  // a tab is not a toggle: clicking the selected one keeps it
        CHECK2(tb.state(easy).selected);
        click(lone);
        CHECK2(!tb.state(lone).selected);
    }
    {  // #1468 (0x34e280 [H]): a selected frame is drawn additive unless Selected_Alpha (or Swap_Texture) asks for alpha.
       // TR's disabled_era_NN red bar has no Selected_Alpha; its era_NN gold selection frame has it.
        ComponentTable st;
        const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(R"(<Root>
<CommandBarComponent Name="glow"><Type>TextButton</Type><Icon_Texture_Name>i_inv.tga</Icon_Texture_Name>
  <Selected_Texture_Name>i_bar.tga</Selected_Texture_Name></CommandBarComponent>
<CommandBarComponent Name="flat"><Type>TextButton</Type><Icon_Texture_Name>i_inv.tga</Icon_Texture_Name>
  <Selected_Texture_Name>i_bar.tga</Selected_Texture_Name><Selected_Alpha>True</Selected_Alpha></CommandBarComponent>
</Root>)"), "selected_alpha.xml");
        CHECK2(doc.ok());
        if (doc.ok()) st.parse(doc.root());
        TextureAtlas sa;
        sa.add({"i_inv.tga", 0, 0, 16, 16, true});
        sa.add({"i_bar.tga", 16, 0, 64, 8, true});
        HudButtons sb;
        sb.bind(st);
        const auto glow = static_cast<uint32_t>(st.find("glow")), flat = static_cast<uint32_t>(st.find("flat"));
        sb.state(glow).selected = sb.state(flat).selected = true;
        HudDrawList g, f;
        sb.draw(g, sa, nullptr, cv, glow, {0, 0}, {}, 0, 0.0);
        sb.draw(f, sa, nullptr, cv, flat, {0, 0}, {}, 0, 0.0);
        CHECK2(g.items(0, HudList::Additive).size() == 1 && g.items(0, HudList::Alpha).size() == 1);  // icon alpha, bar additive
        CHECK2(f.items(0, HudList::Additive).empty() && f.items(0, HudList::Alpha).size() == 2);
        sb.state(glow).selected = false;  // not selected: no bar
        HudDrawList n;
        sb.draw(n, sa, nullptr, cv, glow, {0, 0}, {}, 0, 0.0);
        CHECK2(n.items(0, HudList::Additive).empty() && n.items(0, HudList::Alpha).size() == 1);
    }
    {  // #1097 (0x309af0 [H]): a pad whose picture is set by code keeps it while disabled. Without the flag the
       // Disabled_Texture (the icon's size) is drawn in its place; with it no disabled art, the icon under the tint.
        HudDrawList dd;
        b.draw(dd, atlas, &fonts, cv, opt, {0, 0}, {}, 1, 1.4);
        CHECK2(dd.items(0, HudList::Alpha).size() == 1 && near2(dd.items(0, HudList::Alpha)[0].uv0.x, 190.0f / 256.0f));
        b.state(opt).disabled_keeps_icon = true;
        b.state(opt).tint = Rgba8{128, 128, 128, 255};
        HudDrawList dk;
        b.draw(dk, atlas, &fonts, cv, opt, {0, 0}, {}, 1, 1.4);
        const auto items = dk.items(0, HudList::Alpha);
        // Disabled_Darken on this component greys the icon once more (128 x 128 / 255).
        CHECK2(items.size() == 1 && near2(items[0].uv0.x, 100.0f / 256.0f) && items[0].color.r < 128 && items[0].color.a == 255);
        b.state(opt).disabled_keeps_icon = false;
        b.state(opt).tint = Rgba8{};
    }
    // Frame-style mouse-over (different size than the icon): drawn on top.
    const auto ret = static_cast<uint32_t>(t.find("b_retreat"));
    b.update(static_cast<int32_t>(ret), {}, false, false, 2.0, clicks);
    HudDrawList dl2;
    b.draw(dl2, atlas, &fonts, cv, ret, {0, 0}, {}, 1, 2.0, 2);
    CHECK2(dl2.items(2, HudList::Alpha).size() == 3);
    {  // No-alpha hover frame (r_NN, i_button_unit_frame_select, QA D11): additive over the icon, also for a same-size portrait.
        TextureAtlas fa = stage2_atlas();
        fa.add({"i_button_unit_frame_select.tga", 300, 0, 48, 48, false});
        fa.add({"i_button_sd_test.tga", 300, 60, 50, 50, true});
        fa.add({"i_button_hero_test.tga", 300, 120, 48, 48, true});
        const auto rb = static_cast<uint32_t>(t.find("r_0000"));
        b.update(static_cast<int32_t>(rb), {}, false, false, 2.5, clicks);
        for (const char* icon : {"i_button_sd_test.tga", "i_button_hero_test.tga"}) {
            b.state(rb).icon_override = icon;
            HudDrawList dlf;
            b.draw(dlf, fa, &fonts, cv, rb, {0, 0}, {}, 1, 2.5);
            CHECK2(dlf.items(0, HudList::Alpha).size() == 1 && dlf.items(0, HudList::Additive).size() == 1 &&
                   near2(dlf.items(0, HudList::Additive)[0].uv0.x, 300.0f / 256.0f));
        }
        b.state(rb).icon_override.clear();
        b.update(static_cast<int32_t>(ret), {}, false, false, 2.6, clicks);
    }
    // Dials, overlay, text.
    const auto sb = static_cast<uint32_t>(t.find("special_button_00"));
    ButtonRuntime& r = b.state(sb);
    r.build_fill = 50.9f;
    r.tint = {128, 128, 255, 215};
    r.overlay = true;
    r.text = U"3";
    HudDrawList dl3;
    b.draw(dl3, atlas, &fonts, cv, sb, {0, 0}, {}, 1, 2.0);
    {  // #1842 (0x34e280 [H]): the dial is additive, in whole per cent and its own colours; the tint is the button's
        const auto dial = dl3.items(4, HudList::Additive);
        CHECK2(dial.size() == 1 && near2(dial[0].fill, 50.0f) && dial[0].color == Rgba8{});
        const auto art = dl3.items(4, HudList::Alpha);
        CHECK2(!art.empty() && art[0].color == r.tint && dl3.items(4, HudList::Text).size() == 1);
        CHECK2(std::all_of(art.begin(), art.end(), [](const HudQuad& q) { return q.fill == 100.0f; }));
    }
    r.tint = {};
    CHECK2(b.draw(dl3, atlas, &fonts, cv, hidden, {0, 0}, {}, 1, 2.0).x == 0.0f);  // Hidden data
    // Blink: Blink_Rate = half period, Blink_Duration seconds.
    const CommandBarComponent& oc = t[opt];
    CHECK2(blink_alpha(oc, -1.0, 5.0) == 1.0f && blink_alpha(oc, 0.0, 0.1) == 1.0f && blink_alpha(oc, 0.0, 0.2) == 0.0f &&
           blink_alpha(oc, 0.0, 3.5) == 1.0f);
    // Tooltip after Tooltip_Delay, key per tooltip index, drawn on layer 10.
    b.state(opt).disabled = false;
    b.state(opt).tooltip_index = 1;
    b.update(-1, {}, false, false, 9.0, clicks);
    b.update(static_cast<int32_t>(opt), {}, false, false, 10.0, clicks);
    TooltipState tip;
    const TooltipConfig cfg;
    tip.update(b, t, cfg, 10.2);
    CHECK2(!tip.active());
    tip.update(b, t, cfg, 10.34);
    CHECK2(tip.active() && tip.key(b, t) == "TEXT_SECOND");
    TextDatabase text;
    text.add("TEXT_SECOND", u"Opens the in-game menu with options, save and load");
    HudDrawList dl4;
    CHECK2(tip.draw(dl4, atlas, fonts, cv, t, b, &text, {500, 400}, 1, cfg));
    CHECK2(dl4.items(10, HudList::Alpha).size() >= 1 && dl4.items(10, HudList::Text).size() > 20);
    for (const HudQuad& q : dl4.items(10, HudList::Text))
        CHECK2(q.max.x <= 0.5f * cv.width + 1.0f && q.max.y <= 0.5f * cv.height + 1.0f);
    // HUD_GAPS §2.1 anchor: below-right of the cursor (+8 px, -24 px), flipped at the right / bottom edges.
    auto tip_box = [&](Vec2f px) {
        HudDrawList d;
        tip.draw(d, atlas, fonts, cv, t, b, &text, px, 1, cfg);
        const HudQuad& q = d.items(10, HudList::Alpha).back();  // the back (the faction frame goes under it)
        return std::pair<Vec2f, Vec2f>{q.min, q.max};
    };
    {
        const Vec2f c0 = cv.pixel_to_canvas(300, 300), c8 = cv.pixel_to_canvas(308, 324);
        const auto [mn, mx] = tip_box({300, 300});
        CHECK2(near2(mn.x, c8.x) && near2(mx.y, c8.y) && mn.x > c0.x && mx.y < c0.y);
        const Vec2f rc = cv.pixel_to_canvas(static_cast<float>(cv.screen_width) - 2.0f, static_cast<float>(cv.screen_height) - 2.0f);
        const auto [fmn, fmx] = tip_box({static_cast<float>(cv.screen_width) - 2.0f, static_cast<float>(cv.screen_height) - 2.0f});
        CHECK2(fmx.x < rc.x && fmn.y > rc.y);  // flipped to above-left
    }
    // GameConstants delays and GUIDialogs tooltips.
    const data::XmlDocument gc = data::XmlDocument::parse(std::string_view(
        "<GameConstants><Tooltip_Delay>500</Tooltip_Delay><Encyclopedia_Delay>900</Encyclopedia_Delay></GameConstants>"));
    const TooltipConfig c2 = tooltip_config_from(gc.root());
    CHECK2(near2(static_cast<float>(c2.delay), 0.5f) && near2(static_cast<float>(c2.encyclopedia_delay), 0.9f) &&
           near2(static_cast<float>(c2.long_encyclopedia_delay), 4.0f));
    // the encyclopedia layout (HUD_GAPS §2.2) and the HUD values (legacy docs/re/UI.md §1.2 / §1.7, GALACTIC_DIALOGS §1.3).
    // ledger: verifies GameConstants.Encyclopedia_Population_Offset
    // ledger: verifies GameConstants.Encyclopedia_Name_Offset
    // ledger: verifies GameConstants.Encyclopedia_Cost_Offset
    // ledger: verifies GameConstants.Encyclopedia_Icon_X_Offset
    // ledger: verifies GameConstants.Encyclopedia_Icon_Y_Offset
    // ledger: verifies GameConstants.Encyclopedia_Class_Y_Offset
    // ledger: verifies GameConstants.Health_Bar_Spacing
    // ledger: verifies GameConstants.Radar_Colorize_Selected_Units
    // ledger: verifies GameConstants.Radar_Selected_Units_Color
    // ledger: verifies GameConstants.Battle_Pending_Message_Color
    // ledger: verifies GameConstants.Droid_Date_Color
    // ledger: verifies GameConstants.Droid_Seperator_Color
    {
        CHECK2(near2(c2.enc_population_x, 11.0f) && near2(c2.enc_icon_y, -12.0f) && near2(c2.enc_class_y, 5.0f));  // FoC defaults
        const data::XmlDocument g3 = data::XmlDocument::parse(std::string_view(
            "<GameConstants><Encyclopedia_Population_Offset>1</Encyclopedia_Population_Offset><Encyclopedia_Name_Offset>2"
            "</Encyclopedia_Name_Offset><Encyclopedia_Cost_Offset>3</Encyclopedia_Cost_Offset><Encyclopedia_Icon_X_Offset>4"
            "</Encyclopedia_Icon_X_Offset><Encyclopedia_Icon_Y_Offset>-5</Encyclopedia_Icon_Y_Offset><Encyclopedia_Class_Y_Offset>6"
            "</Encyclopedia_Class_Y_Offset><Health_Bar_Spacing>3.5</Health_Bar_Spacing><Radar_Colorize_Selected_Units>No"
            "</Radar_Colorize_Selected_Units><Radar_Selected_Units_Color>1, 2, 3, 4</Radar_Selected_Units_Color>"
            "<Battle_Pending_Message_Color> 9 8 7 </Battle_Pending_Message_Color><Droid_Date_Color>10 20 30</Droid_Date_Color>"
            "<Droid_Seperator_Color>40 50 60 70</Droid_Seperator_Color></GameConstants>"));
        const TooltipConfig c3 = tooltip_config_from(g3.root());
        CHECK2(near2(c3.enc_population_x, 1.0f) && near2(c3.enc_name_x, 2.0f) && near2(c3.enc_cost_x, 3.0f) && near2(c3.enc_icon_x, 4.0f) &&
               near2(c3.enc_icon_y, -5.0f) && near2(c3.enc_class_y, 6.0f));
        // #698 Associated_Text (0x349a20 [H]): a component's text at creation, localised; the key without an entry
        {
            ComponentTable at;
            const data::XmlDocument cx = data::XmlDocument::parse(std::string_view(
                "<CommandBarComponents><CommandBarComponent Name=\"gc_header\"><Type>TextButton</Type>"
                "<Associated_Text>TEXT_GC_HEADER</Associated_Text></CommandBarComponent>"
                "<CommandBarComponent Name=\"gc_missing\"><Type>TextButton</Type><Associated_Text>TEXT_NOT_THERE</Associated_Text>"
                "</CommandBarComponent><CommandBarComponent Name=\"gc_plain\"><Type>TextButton</Type></CommandBarComponent>"
                "</CommandBarComponents>"));
            at.parse(cx.root());
            TextDatabase td;
            td.add("TEXT_GC_HEADER", u"Galactic Conquest");
            HudButtons hb;
            hb.bind(at);
            hb.apply_associated_text(&td);
            CHECK2(hb.state(static_cast<uint32_t>(at.find("gc_header"))).text == U"Galactic Conquest");
            CHECK2(hb.state(static_cast<uint32_t>(at.find("gc_missing"))).text == U"TEXT_NOT_THERE");
            CHECK2(hb.state(static_cast<uint32_t>(at.find("gc_plain"))).text.empty());
        }
        const HudConstants h0 = hud_constants_from(gc.root()), h3 = hud_constants_from(g3.root());
        CHECK2(near2(h0.health_bar_spacing, 2.0f) && h0.radar_colorize_selected && (h0.battle_pending_color == Rgba8{255, 32, 32, 240}));
        CHECK2(near2(h3.health_bar_spacing, 3.5f) && !h3.radar_colorize_selected && (h3.radar_selected_color == Rgba8{1, 2, 3, 4}) &&
               (h3.battle_pending_color == Rgba8{9, 8, 7, 255}));
        // P4_SIM_SYSTEMS §2.7.2: the Droid Log date / separator row colours (FoC 255 0 0 / 128 128 128).
        CHECK2((h0.droid_date_color == Rgba8{255, 0, 0, 255}) && (h0.droid_separator_color == Rgba8{128, 128, 128, 255}));
        CHECK2((h3.droid_date_color == Rgba8{10, 20, 30, 255}) && (h3.droid_separator_color == Rgba8{40, 50, 60, 70}));
        // mcx4 t14 / t15 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "GameConstants.Win_Lose_Message_Font"): the banner font, the last
        // Win_Lose_Message_Font_Size wins, and the Win_Message_Color / Lose_Message_Color pair.
        // ledger: verifies GameConstants.Win_Lose_Message_Font
        // ledger: verifies GameConstants.Win_Lose_Message_Font_Size
        // ledger: verifies GameConstants.Win_Message_Color
        // ledger: verifies GameConstants.Lose_Message_Color
        CHECK2(h0.win_lose_font == "EmpireAtWar-Bold" && near2(h0.win_lose_font_size, 24.0f) &&
               (h0.win_message_color == Rgba8{223, 243, 255, 255}) && (h0.lose_message_color == Rgba8{255, 244, 223, 255}));
        const data::XmlDocument g4 = data::XmlDocument::parse(std::string_view(
            "<GameConstants><Win_Lose_Message_Font>Arial</Win_Lose_Message_Font><Win_Lose_Message_Font_Size>36"
            "</Win_Lose_Message_Font_Size><Win_Lose_Message_Font_Size>24</Win_Lose_Message_Font_Size><Win_Message_Color>1 2 3"
            "</Win_Message_Color><Lose_Message_Color>4 5 6 7</Lose_Message_Color></GameConstants>"));
        const HudConstants h4 = hud_constants_from(g4.root());
        CHECK2(h4.win_lose_font == "Arial" && near2(h4.win_lose_font_size, 24.0f) && (h4.win_message_color == Rgba8{1, 2, 3, 255}) &&
               (h4.lose_message_color == Rgba8{4, 5, 6, 7}));
        // #727 SpaceReinforceFeedbackOnlyWhileDragging (0x4d8de0 [H], FoC false): off, the grid follows the reinforcement
        // list; on, the drop-point pick.
        // ledger: verifies GameConstants.SpaceReinforceFeedbackOnlyWhileDragging
        const data::XmlDocument gsr = data::XmlDocument::parse(std::string_view(
            "<GameConstants><SpaceReinforceFeedbackOnlyWhileDragging>true</SpaceReinforceFeedbackOnlyWhileDragging></GameConstants>"));
        CHECK2(!h0.space_reinforce_feedback_only_while_dragging && hud_constants_from(gsr.root()).space_reinforce_feedback_only_while_dragging);
        // (only_while_dragging, reinforce_list_open, placing)
        constexpr bool kFoc = false, kDragOnly = true, kListOpen = true, kListShut = false, kPlacing = true, kIdle = false;
        CHECK2(space_reinforce_overlay_shown(kFoc, kListOpen, kIdle) && space_reinforce_overlay_shown(kFoc, kListOpen, kPlacing) &&
               !space_reinforce_overlay_shown(kFoc, kListShut, kPlacing) && !space_reinforce_overlay_shown(kFoc, kListShut, kIdle));
        CHECK2(space_reinforce_overlay_shown(kDragOnly, kListShut, kPlacing) && space_reinforce_overlay_shown(kDragOnly, kListOpen, kPlacing) &&
               !space_reinforce_overlay_shown(kDragOnly, kListOpen, kIdle));
        // #727 the build-queue pad tints (0x3e6220 [H], FoC 128 128 255 215 / 255 128 128 215).
        // ledger: verifies GameConstants.Left_Queue_Tint
        // ledger: verifies GameConstants.Right_Queue_Tint
        CHECK2((h0.left_queue_tint == Rgba8{128, 128, 255, 215}) && (h0.right_queue_tint == Rgba8{255, 128, 128, 215}));
        const data::XmlDocument gqt = data::XmlDocument::parse(std::string_view(
            "<GameConstants><Left_Queue_Tint>1 2 3 4</Left_Queue_Tint><Right_Queue_Tint>5 6 7</Right_Queue_Tint></GameConstants>"));
        const HudConstants hqt = hud_constants_from(gqt.root());
        CHECK2((hqt.left_queue_tint == Rgba8{1, 2, 3, 4}) && (hqt.right_queue_tint == Rgba8{5, 6, 7, 255}));
        // #731 the land reinforcement preview colours (0x345c0 [H], FoC 0 128 0 128 / 128 0 0 128).
        // ledger: verifies GameConstants.ReinforcementOverlayGoodColor
        // ledger: verifies GameConstants.ReinforcementOverlayBadColor
        CHECK2((h0.reinforcement_overlay_good == Rgba8{0, 128, 0, 128}) && (h0.reinforcement_overlay_bad == Rgba8{128, 0, 0, 128}));
        const data::XmlDocument gro = data::XmlDocument::parse(std::string_view(
            "<GameConstants><ReinforcementOverlayGoodColor>1 2 3 4</ReinforcementOverlayGoodColor><ReinforcementOverlayBadColor>"
            "5, 6, 7</ReinforcementOverlayBadColor></GameConstants>"));
        const HudConstants hro = hud_constants_from(gro.root());
        CHECK2((hro.reinforcement_overlay_good == Rgba8{1, 2, 3, 4}) && (hro.reinforcement_overlay_bad == Rgba8{5, 6, 7, 255}));
        // #1281 the setup-phase invalid drag colour (0x3bd840 [H], FoC 200,0,0,0).
        // ledger: verifies GameConstants.SetupPhaseInvalidDragColor
        CHECK2((h0.setup_invalid_drag_color == Rgba8{200, 0, 0, 0}));
        const data::XmlDocument gsd = data::XmlDocument::parse(std::string_view(
            "<GameConstants><SetupPhaseInvalidDragColor>10,20,30,40</SetupPhaseInvalidDragColor></GameConstants>"));
        CHECK2((hud_constants_from(gsd.root()).setup_invalid_drag_color == Rgba8{10, 20, 30, 40}));
        // #731 the ground colour tints (0x5ee820 [H], FoC 0,255,0 / 0,0,255 / 255,255,0 / 255,0,0 / 0,255,255).
        // ledger: verifies GameConstants.Good_Ground_Color_Tint
        // ledger: verifies GameConstants.High_Ground_Color_Tint
        // ledger: verifies GameConstants.Slow_Ground_Color_Tint
        // ledger: verifies GameConstants.Lava_Ground_Color_Tint
        // ledger: verifies GameConstants.Infantry_Ground_Color_Tint
        CHECK2((h0.good_ground_tint == Rgba8{0, 255, 0, 255}) && (h0.high_ground_tint == Rgba8{0, 0, 255, 255}) &&
               (h0.slow_ground_tint == Rgba8{255, 255, 0, 255}) && (h0.lava_ground_tint == Rgba8{255, 0, 0, 255}) &&
               (h0.infantry_ground_tint == Rgba8{0, 255, 255, 255}));
        const data::XmlDocument ggt = data::XmlDocument::parse(std::string_view(
            "<GameConstants><Good_Ground_Color_Tint>1, 2, 3</Good_Ground_Color_Tint><High_Ground_Color_Tint>4 5 6"
            "</High_Ground_Color_Tint><Slow_Ground_Color_Tint>7 8 9</Slow_Ground_Color_Tint><Lava_Ground_Color_Tint>10 11 12"
            "</Lava_Ground_Color_Tint><Infantry_Ground_Color_Tint>13 14 15</Infantry_Ground_Color_Tint></GameConstants>"));
        const HudConstants hgt = hud_constants_from(ggt.root());
        CHECK2((hgt.good_ground_tint == Rgba8{1, 2, 3, 255}) && (hgt.high_ground_tint == Rgba8{4, 5, 6, 255}) &&
               (hgt.slow_ground_tint == Rgba8{7, 8, 9, 255}) && (hgt.lava_ground_tint == Rgba8{10, 11, 12, 255}) &&
               (hgt.infantry_ground_tint == Rgba8{13, 14, 15, 255}));
        {  // the per-unit step (ground_tint_step): (prev, surface, set, running effect type)
            using GT = GroundTint;
            CHECK2(ground_tint_of(12) == GT::Good && ground_tint_of(13) == GT::High && ground_tint_of(14) == GT::Slow &&
                   ground_tint_of(4) == GT::Slow && ground_tint_of(15) == GT::Lava && ground_tint_of(8) == GT::Lava &&
                   ground_tint_of(16) == GT::Infantry && ground_tint_of(0) == GT::None && ground_tint_of(6) == GT::None);
            GroundTintAction a = ground_tint_step(0, 12, true, 0);  // entering good ground: the good tint
            CHECK2(!a.clear && a.start == GT::Good);
            a = ground_tint_step(0, 12, false, 0);  // its branch does not apply (no mods / converted): nothing
            CHECK2(!a.clear && a.start == GT::None);
            a = ground_tint_step(12, 12, true, 5);  // staying while the effect runs: nothing
            CHECK2(!a.clear && a.start == GT::None);
            a = ground_tint_step(12, 12, true, 0);  // staying with no effect running: again
            CHECK2(a.start == GT::Good);
            a = ground_tint_step(12, 13, true, 5);  // good -> high (13 in the keep set): no clear, the high tint replaces
            CHECK2(!a.clear && a.start == GT::High);
            a = ground_tint_step(13, 0, false, 5);  // high -> plain ground (outside the keep set): cleared
            CHECK2(a.clear && a.start == GT::None);
            a = ground_tint_step(13, 0, false, 1);  // a running Color_Flash is not ours: kept
            CHECK2(!a.clear);
            a = ground_tint_step(13, 6, false, 5);  // -> 6 (in the keep set): kept
            CHECK2(!a.clear);
            a = ground_tint_step(16, 0, false, 5);  // leaving infantry ground: cleared
            CHECK2(a.clear);
            a = ground_tint_step(12, 16, true, 5);  // good -> infantry ground: cleared, then the infantry tint
            CHECK2(a.clear && a.start == GT::Infantry);
            a = ground_tint_step(0, 3, false, 5);  // between plain surfaces: nothing
            CHECK2(!a.clear && a.start == GT::None);
        }
        // ledger: verifies GameConstants.CB_Flash_Count
        const data::XmlDocument g5 = data::XmlDocument::parse(std::string_view("<GameConstants><CB_Flash_Count>7</CB_Flash_Count></GameConstants>"));
        CHECK2(h0.cb_flash_count == 4 && hud_constants_from(g5.root()).cb_flash_count == 7);  // CB_Flash_Count (FoC 4)
        // #698 the command bar's build button counts (retail defaults 26 / 24, 0x2cb1d1); a mod's 34 / 26 replaces them
        const data::XmlDocument grc = data::XmlDocument::parse(std::string_view(
            "<GameConstants><Strategic_Command_Bar_Buildable_Row_Count>34</Strategic_Command_Bar_Buildable_Row_Count>"
            "<Tactical_Command_Bar_Buildable_Row_Count>26</Tactical_Command_Bar_Buildable_Row_Count></GameConstants>"));
        CHECK2(h0.strategic_build_buttons == 26 && h0.tactical_build_buttons == 24);
        CHECK2(hud_constants_from(grc.root()).strategic_build_buttons == 34 && hud_constants_from(grc.root()).tactical_build_buttons == 26);
        // #296 the lt_weather_icon thresholds (FoC 0.4 / 0.5).
        // ledger: verifies GameConstants.Min_Accuracy_For_Icon
        // ledger: verifies GameConstants.Min_Sight_Range_For_Icon
        const data::XmlDocument gwx = data::XmlDocument::parse(std::string_view(
            "<GameConstants><Min_Accuracy_For_Icon>0.25</Min_Accuracy_For_Icon><Min_Sight_Range_For_Icon>0.75</Min_Sight_Range_For_Icon></GameConstants>"));
        const HudConstants hwx = hud_constants_from(gwx.root());
        CHECK2(near2(h0.min_accuracy_for_icon, 0.4f) && near2(h0.min_sight_range_for_icon, 0.5f) &&
               near2(hwx.min_accuracy_for_icon, 0.25f) && near2(hwx.min_sight_range_for_icon, 0.75f));
        // #727 the land waypoint line's dashes (FoC 5 / 5 / 1).
        // ledger: verifies GameConstants.WaypointLineLandDashLength
        // ledger: verifies GameConstants.WaypointLineLandGapLength
        // ledger: verifies GameConstants.WaypointLineLandDashVelocity
        const data::XmlDocument gwp = data::XmlDocument::parse(std::string_view(
            "<GameConstants><WaypointLineLandDashLength>8</WaypointLineLandDashLength><WaypointLineLandGapLength>2</WaypointLineLandGapLength>"
            "<WaypointLineLandDashVelocity>0.5</WaypointLineLandDashVelocity></GameConstants>"));
        const HudConstants hwp = hud_constants_from(gwp.root());
        CHECK2(near2(h0.waypoint_dash_length, 5.0f) && near2(h0.waypoint_gap_length, 5.0f) && near2(h0.waypoint_dash_velocity, 1.0f) &&
               near2(hwp.waypoint_dash_length, 8.0f) && near2(hwp.waypoint_gap_length, 2.0f) && near2(hwp.waypoint_dash_velocity, 0.5f));
        {  // #734 WaypointLineTextureName (0x3e9e0): FoC w_generic_white.tga
            // ledger: verifies GameConstants.WaypointLineTextureName
            const data::XmlDocument gwt = data::XmlDocument::parse(std::string_view(
                "<GameConstants><WaypointLineTextureName>w_dashed.tga</WaypointLineTextureName></GameConstants>"));
            CHECK2(h0.waypoint_texture == "w_generic_white.tga" && hud_constants_from(gwt.root()).waypoint_texture == "w_dashed.tga");
        }
        // mcx4 t14 (legacy docs/re/MCX4_PRES_RE_ANSWERS_2.md Q1): the countdown column - Game_Play_UI_Countdown_Font_Name (default
        // empty), Game_Play_UI_Countdown_Font_Size (12), GUI_Tactical_Countdown_Timers_Screen_X / GUI_Tactical_Countdown_Timers_Screen_Y,
        // GUI_Strategic_Countdown_Timers_Screen_X / GUI_Strategic_Countdown_Timers_Screen_Y and
        // GUI_Strategic_Countdown_Timers_Screen_Spacing.
        // ledger: verifies GameConstants.Game_Play_UI_Countdown_Font_Name
        // ledger: verifies GameConstants.Game_Play_UI_Countdown_Font_Size
        // ledger: verifies GameConstants.GUI_Tactical_Countdown_Timers_Screen_X
        // ledger: verifies GameConstants.GUI_Tactical_Countdown_Timers_Screen_Y
        // ledger: verifies GameConstants.GUI_Strategic_Countdown_Timers_Screen_X
        // ledger: verifies GameConstants.GUI_Strategic_Countdown_Timers_Screen_Y
        // ledger: verifies GameConstants.GUI_Strategic_Countdown_Timers_Screen_Spacing
        CHECK2(h0.countdown_font.empty() && near2(h0.countdown_font_size, 12.0f));
        const data::XmlDocument g6 = data::XmlDocument::parse(std::string_view(
            "<GameConstants><Game_Play_UI_Countdown_Font_Name>Arial</Game_Play_UI_Countdown_Font_Name><Game_Play_UI_Countdown_Font_Size>"
            "14</Game_Play_UI_Countdown_Font_Size><GUI_Tactical_Countdown_Timers_Screen_X> 0.25 </GUI_Tactical_Countdown_Timers_Screen_X>"
            "<GUI_Tactical_Countdown_Timers_Screen_Y>0.5</GUI_Tactical_Countdown_Timers_Screen_Y><GUI_Strategic_Countdown_Timers_Screen_X>"
            "0.125</GUI_Strategic_Countdown_Timers_Screen_X><GUI_Strategic_Countdown_Timers_Screen_Y>0.75</GUI_Strategic_Countdown_Timers_Screen_Y>"
            "<GUI_Strategic_Countdown_Timers_Screen_Spacing>0.0625</GUI_Strategic_Countdown_Timers_Screen_Spacing></GameConstants>"));
        const HudConstants h6 = hud_constants_from(g6.root());
        {  // mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md font families): Command_Bar_Default_Font_Name / Command_Bar_Default_Font_Size,
           // Text_Button_Default_Font_Name / Text_Button_Default_Font_Size, Game_Object_Name_Font_Name /
           // Game_Object_Name_Font_Size, Tool_Tip_Font_Name / Tool_Tip_Font_Size; FoC EmpireAtWar-Medium 7 / Arial 7.
            // ledger: verifies GameConstants.Command_Bar_Default_Font_Name
            // ledger: verifies GameConstants.Command_Bar_Default_Font_Size
            // ledger: verifies GameConstants.Text_Button_Default_Font_Name
            // ledger: verifies GameConstants.Text_Button_Default_Font_Size
            // ledger: verifies GameConstants.Game_Object_Name_Font_Name
            // ledger: verifies GameConstants.Game_Object_Name_Font_Size
            // ledger: verifies GameConstants.Tool_Tip_Font_Name
            // ledger: verifies GameConstants.Tool_Tip_Font_Size
            CHECK2(h0.fonts.text_face == "EmpireAtWar-Medium" && near2(h0.fonts.text_size, 7.0f) && h0.fonts.tooltip_face == "Arial");
            // #1249 Tool_Tip_Small_Font_Name / Tool_Tip_Small_Font_Size (0x3b1a60): FoC Arial 5
            // ledger: verifies GameConstants.Tool_Tip_Small_Font_Name
            // ledger: verifies GameConstants.Tool_Tip_Small_Font_Size
            CHECK2(h0.fonts.tooltip_small_face == "Arial" && near2(h0.fonts.tooltip_small_size, 5.0f));
            const data::XmlDocument gs = data::XmlDocument::parse(std::string_view(
                "<GameConstants><Tool_Tip_Small_Font_Name>Tahoma</Tool_Tip_Small_Font_Name>"
                "<Tool_Tip_Small_Font_Size>6</Tool_Tip_Small_Font_Size></GameConstants>"));
            const HudConstants hs = hud_constants_from(gs.root());
            CHECK2(hs.fonts.tooltip_small_face == "Tahoma" && near2(hs.fonts.tooltip_small_size, 6.0f));
            {  // #1249 the hard-point tooltip's line (0x39d8f0) and panel (0x3b1b50)
                CHECK2(hardpoint_tooltip_text(U"Hangar", 0.756f) == U"Hangar - 75%" && hardpoint_tooltip_text(U"Hangar", 1.5f) == U"Hangar - 100%");
                const ObjectTooltipLayout ly = layout_object_tooltip(120.0f, 14.0f, 10.0f, 1000.0f, 800.0f, 50.0f, 60.0f);
                CHECK2(near2(ly.pad_x, 3.5f) && near2(ly.pad_y, 2.8f) && near2(ly.x, 50.0f) && near2(ly.y, 92.0f));
                CHECK2(near2(ly.bar_width, 100.0f) && near2(ly.bar_height, 4.0f) && near2(ly.width, 127.0f) && near2(ly.height, 24.0f + 5.6f));
                CHECK2(near2(ly.text_y, 92.0f + 2.8f) && near2(ly.bar_y, 92.0f + 2.8f + 14.0f + 3.0f));
                const ObjectTooltipLayout edge = layout_object_tooltip(60.0f, 14.0f, 10.0f, 1000.0f, 800.0f, 990.0f, 790.0f);
                CHECK2(near2(edge.width, 107.0f) && near2(edge.x + edge.width, 980.0f) && near2(edge.y + edge.height, 784.0f));  // the bar, kept inside 0.98
            }
            // ledger: verifies GameConstants.Text_Reveal_Rate
            CHECK2(near2(h0.text_reveal_rate, 120.0f));  // Text_Reveal_Rate (FoC 120)
            // mcx4 t14 (legacy docs/re/MCX4_PRES_RE_ANSWERS_3.md Q2): Num_Structures_For_Medium_Planet_Name 3 /
            // Num_Structures_For_Large_Planet_Name 5 pick the g_planet_name Alternate_Font_Name entry.
            // ledger: verifies GameConstants.Num_Structures_For_Medium_Planet_Name
            // ledger: verifies GameConstants.Num_Structures_For_Large_Planet_Name
            CHECK2(h0.medium_planet_structures == 3 && h0.large_planet_structures == 5);
            static_assert(planet_label_class(2, 3, 5) == 0 && planet_label_class(3, 3, 5) == 1 && planet_label_class(4, 3, 5) == 1 &&
                          planet_label_class(5, 3, 5) == 2);
            CHECK2(alternate_font_entry("EmpireAtWar-Medium, EmpireAtWar-Medium, EmpireAtWar-Bold", 2) == "EmpireAtWar-Bold");
            CHECK2(alternate_font_entry("A,B", 0) == "A" && alternate_font_entry("A,B", 1) == "B" && alternate_font_entry("A,B", 2).empty());
            const data::XmlDocument g8 = data::XmlDocument::parse(std::string_view("<GameConstants><Text_Reveal_Rate>60</Text_Reveal_Rate></GameConstants>"));
            CHECK2(near2(hud_constants_from(g8.root()).text_reveal_rate, 60.0f));
            const data::XmlDocument g7 = data::XmlDocument::parse(std::string_view(
                "<GameConstants><Command_Bar_Default_Font_Name>Arial</Command_Bar_Default_Font_Name><Command_Bar_Default_Font_Size>8"
                "</Command_Bar_Default_Font_Size><Text_Button_Default_Font_Name>EmpireAtWar-Bold</Text_Button_Default_Font_Name>"
                "<Text_Button_Default_Font_Size>9</Text_Button_Default_Font_Size><Game_Object_Name_Font_Name>EmpireAtWar-light"
                "</Game_Object_Name_Font_Name><Game_Object_Name_Font_Size>10</Game_Object_Name_Font_Size><Tool_Tip_Font_Name>"
                "EmpireAtWar-Medium</Tool_Tip_Font_Name><Tool_Tip_Font_Size>11</Tool_Tip_Font_Size></GameConstants>"));
            const DefaultFonts d7 = hud_constants_from(g7.root()).fonts;
            CHECK2(d7.text_face == "Arial" && near2(d7.text_size, 8.0f) && d7.button_face == "EmpireAtWar-Bold" &&
                   near2(d7.button_size, 9.0f) && d7.world_face == "EmpireAtWar-light" && near2(d7.world_size, 10.0f) &&
                   d7.tooltip_face == "EmpireAtWar-Medium" && near2(d7.tooltip_size, 11.0f));
            auto dbox = make_box_rasterizer();
            FontCache dfc(*dbox);
            dfc.set_defaults(d7);
            CHECK2(dfc.component_font({}, 0.0f, FontUse::Tooltip, 768) == dfc.font("EmpireAtWar-Medium", 11.0f, 768));
            CHECK2(dfc.component_font({}, 0.0f, FontUse::Button, 768) == dfc.font("EmpireAtWar-Bold", 9.0f, 768));
            CHECK2(dfc.component_font({}, 0.0f, FontUse::World, 768) == dfc.font("EmpireAtWar-light", 10.0f, 768));
            // size only: text face; a command-bar component's font is bold (#1468, 0x349a20)
            CHECK2(dfc.component_font({}, 12.0f, FontUse::Button, 768) == dfc.font("Arial", 12.0f, 768, 1.0f, true));
            CHECK2(dfc.component_font("EmpireAtWar-Bold", 0.0f, FontUse::Text, 768) == dfc.font("EmpireAtWar-Bold", 8.0f, 768));
        }
        CHECK2(h6.countdown_font == "Arial" && near2(h6.countdown_font_size, 14.0f) && near2(h6.tactical_countdown_x, 0.25f) &&
               near2(h6.tactical_countdown_y, 0.5f) && near2(h6.strategic_countdown_x, 0.125f) &&
               near2(h6.strategic_countdown_y, 0.75f) && near2(h6.strategic_countdown_spacing, 0.0625f));
    }
    const data::XmlDocument gd = data::XmlDocument::parse(std::string_view(
        "<GUIDialogs><Tooltips><IDC_COMBAT_EFF_TIP><TextID>TEXT_COMBAT_EFF_TOOLTIP</TextID></IDC_COMBAT_EFF_TIP></Tooltips></GUIDialogs>"));
    const auto dt = parse_dialog_tooltips(gd.root());
    CHECK2(dt.size() == 1 && dt.at("IDC_COMBAT_EFF_TIP") == "TEXT_COMBAT_EFF_TOOLTIP");
}

// ------------------------------------------------------------------------------------------- radar
void test_radar() {
    const char* xml = R"(<RadarMap><RadarMapEvents>
      <Radar_Map_Event name="Default_Click"><Event_Model_Name>I_minimap_default_click.alo</Event_Model_Name>
        <Event_Model_Scale>0.001</Event_Model_Scale><Event_Duration>.8</Event_Duration><Event_Single_Instance>No</Event_Single_Instance></Radar_Map_Event>
      <Radar_Map_Event name="Interdict_Activated"><Event_Model_Name>I_minimap_beacon.alo</Event_Model_Name>
        <Event_Single_Instance>Yes</Event_Single_Instance><Event_Persistent>Yes</Event_Persistent></Radar_Map_Event>
      </RadarMapEvents><RadarMapSettings>
      <Space_FOW_Color>25, 66, 120, 100 </Space_FOW_Color><Land_FOW_Color>10, 10, 10, 100</Land_FOW_Color>
      <Land_Backdrop_Texture_Name>i_radar_map_grid.tga</Land_Backdrop_Texture_Name >
      <Passability_Color_Settings name="Default"><Color name="passability_water">140,176,200,255</Color>
        <Color name="passability_clear">228,228,228,255</Color></Passability_Color_Settings>
      <Passability_Color_Settings name="Temperate"><Color name="passability_clear">152,203,95,255</Color></Passability_Color_Settings>
      </RadarMapSettings></RadarMap>)";
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml));
    RadarSettings s;
    CHECK2(s.parse(doc.root()));
    const RadarEventType* click = s.event("default_click");
    CHECK2(click && near2(click->duration, 0.8f) && click->model == "I_minimap_default_click.alo" && !click->single_instance);
    const RadarEventType* inter = s.event("Interdict_Activated");
    CHECK2(inter && inter->persistent && inter->single_instance);
    // the Event_* scratch values carry over (Interdict_Activated has no Event_Duration: Default_Click's .8).
    CHECK2(inter && near2(inter->duration, 0.8f) && near2(inter->scale, 0.001f));
    {  // #727 Use_Event_System (0x355e00 [H]): on by default (0x355650); off, an add places nothing.
        // ledger: verifies RadarMapSettings.Use_Event_System
        const data::XmlDocument ud = data::XmlDocument::parse(std::string_view(
            "<RadarMap><RadarMapSettings><Use_Event_System>No</Use_Event_System></RadarMapSettings></RadarMap>"));
        RadarSettings off;
        CHECK2(s.use_event_system && off.parse(ud.root()) && !off.use_event_system);
        RadarEvents ev;
        CHECK2(ev.add(off, "Default_Click", 1.0f, 2.0f) == 0 && ev.items().empty());
        CHECK2(ev.add(s, "Default_Click", 1.0f, 2.0f) != 0 && ev.items().size() == 1);
    }
    {  // #1252 the guide rectangle (0x358ea0 [H]): off by default (FoC No); Yes boxes the footprint
        // ledger: verifies RadarMapSettings.Land_Is_Guide_Rectangle
        // ledger: verifies RadarMapSettings.Space_Is_Guide_Rectangle
        const data::XmlDocument gd = data::XmlDocument::parse(std::string_view(
            "<RadarMap><RadarMapSettings><Land_Is_Guide_Rectangle>Yes</Land_Is_Guide_Rectangle>"
            "<Space_Is_Guide_Rectangle>No</Space_Is_Guide_Rectangle></RadarMapSettings></RadarMap>"));
        RadarSettings g;
        CHECK2(!s.land_guide_rectangle && !s.space_guide_rectangle && g.parse(gd.root()) && g.land_guide_rectangle &&
               !g.space_guide_rectangle);
        RadarFootprint fp;
        fp.has_polygon = true;
        fp.count = 4;
        fp.verts = {Vec2f{-10, 0}, Vec2f{10, 0}, Vec2f{30, 40}, Vec2f{-30, 40}, Vec2f{}};  // the trapezoid
        radar_guide_rectangle(fp);
        CHECK2(fp.count == 4 && fp.verts[0].x == -30.0f && fp.verts[0].y == 0.0f && fp.verts[1].x == 30.0f &&
               fp.verts[2].y == 40.0f && fp.verts[3].x == -30.0f && fp.verts[3].y == 40.0f);
        RadarFootprint none;
        radar_guide_rectangle(none);
        CHECK2(!none.has_polygon && none.count == 0);
    }
    {  // #1069 (0x2696f0 [H]): the terrain category colour SPACE is the space radar's base fill, wherever it stands.
        const data::XmlDocument sd = data::XmlDocument::parse(std::string_view(
            "<RadarMap><RadarMapSettings><Passability_Color_Settings name=\"Snow\"></Passability_Color_Settings>"
            "<Color name=\"default\">9,9,9,255</Color><Color name=\"space\">12, 30, 51, 255</Color></RadarMapSettings></RadarMap>"));
        RadarSettings sp;
        sp.space_fill = {};
        CHECK2(sp.parse(sd.root()) && sp.space_fill == (Rgba8{12, 30, 51, 255}) && RadarSettings{}.space_fill == (Rgba8{12, 30, 51, 255}));
    }
    {  // whole-file walk: no path check, known tags at any depth; a fresh record keeps 0.0125 / 2.0 until an Event_* field
        const char* walk = R"(<Mod_Radar><Radar_Map_Event name="A"><Event_Model_Name>a.alo</Event_Model_Name></Radar_Map_Event>
          <Wrapper><Radar_Map_Event name="B"><Event_Persistent>Yes</Event_Persistent></Radar_Map_Event>
          <Deep><Space_Backdrop_Texture_Name>mod_grid.tga</Space_Backdrop_Texture_Name></Deep></Wrapper>
          <Radar_Map_Event name="C"><Event_Duration>3</Event_Duration></Radar_Map_Event>
          <Passability_Color_Settings name="Default"><Color name="passability_clear">1,2,3,255</Color></Passability_Color_Settings>
          <Passability_Color_Settings name="Urban"></Passability_Color_Settings><Color name="passability_clear">9,9,9,255</Color>
          </Mod_Radar>)";
        const data::XmlDocument wd = data::XmlDocument::parse(std::string_view(walk));
        RadarSettings w;
        CHECK2(w.parse(wd.root()));
        const RadarEventType* ea = w.event("a");
        const RadarEventType* eb = w.event("B");
        const RadarEventType* ec = w.event("C");
        CHECK2(ea && ea->model == "a.alo" && near2(ea->scale, 0.0125f) && near2(ea->duration, 2.0f) && !ea->persistent);
        CHECK2(eb && eb->persistent && near2(eb->duration, 2.0f) && near2(eb->scale, 0.0125f));
        CHECK2(ec && ec->persistent && near2(ec->duration, 3.0f));  // persistent carried over from B
        CHECK2(w.space_backdrop == "mod_grid.tga");
        // the block stays selected after its element ends: the loose Color writes Urban's block
        CHECK2(w.palette("Urban")[static_cast<size_t>(Passability::Clear)] == (Rgba8{9, 9, 9, 255}) &&
               w.palette("Desert")[static_cast<size_t>(Passability::Clear)] == (Rgba8{1, 2, 3, 255}));
    }
    CHECK2(s.space_fow == (Rgba8{25, 66, 120, 100}) && s.land_fow == (Rgba8{10, 10, 10, 100}));
    const PassabilityPalette temp = s.palette("temperate"), def = s.palette("Volcanic");
    CHECK2(temp[static_cast<size_t>(Passability::Clear)] == (Rgba8{152, 203, 95, 255}) &&
           temp[static_cast<size_t>(Passability::Water)] == (Rgba8{140, 176, 200, 255}) &&
           def[static_cast<size_t>(Passability::Clear)] == (Rgba8{228, 228, 228, 255}));
    // Image: 2x2 terrain (row 0 = south), fog 2x1 (west fogged, east visible), out 4x4 (row 0 = north).
    const uint8_t cls[4] = {static_cast<uint8_t>(Passability::Clear), static_cast<uint8_t>(Passability::Water),
                            static_cast<uint8_t>(Passability::Clear), static_cast<uint8_t>(Passability::Water)};
    const std::vector<uint8_t> terrain = passability_rgba(cls, temp);
    const uint8_t fog[2] = {0, 255};
    RadarImage img;
    img.build(4, terrain, 2, 2, fog, 2, 1, s.land_fow);
    CHECK2(img.width() == 4 && img.rgba().size() == 64 && img.generation() == 1);
    const uint8_t* west = &img.rgba()[0];        // north-west: clear, fogged
    const uint8_t* east = &img.rgba()[3 * 4];    // north-east: water, visible
    const float a = 100.0f / 255.0f;
    CHECK2(west[0] == static_cast<uint8_t>(std::lround(152 + (10 - 152) * a)) && east[0] == 140 && east[3] == 255);
    img.build(4, terrain, 2, 2, fog, 2, 1, s.land_fow);
    CHECK2(img.generation() == 1);  // unchanged inputs: no re-upload
    const uint8_t fog2[2] = {255, 255};
    img.build(4, {}, 0, 0, fog2, 2, 1, s.space_fow);
    CHECK2(img.generation() == 2 && img.rgba()[3] == 0);  // space: visible = transparent
    // #1021 asteroid fields (Space_Asteroid_Field_Color / _Border_Color; the field layer 0x268fb0 [H]): a disc of radius 500
    // at the map centre on a 16 x 16 space radar over a 2000 x 2000 box (125 world units per texel). The inside is the fill
    // colour at its alpha; the edge is a soft fringe lighter than the fill (the blurred border mask), never above the
    // colours' alpha; far texels stay transparent. The fog does not cover the field (the layer is drawn after it).
    {
        const RadarField field{0.0f, 0.0f, 500.0f};
        RadarFieldPaint paint;
        paint.fields = std::span<const RadarField>(&field, 1);
        paint.min_x = paint.min_y = -1000;
        paint.max_x = paint.max_y = 1000;
        paint.fill = s.space_asteroid;
        paint.border = s.space_asteroid_border;
        RadarImage af;
        af.build(16, {}, 0, 0, {}, 0, 0, s.space_fow, paint);
        const auto texel = [&](const RadarImage& im, uint32_t x, uint32_t y) { return &im.rgba()[(static_cast<size_t>(y) * 16 + x) * 4]; };
        CHECK2(texel(af, 8, 8)[0] == s.space_asteroid.r && texel(af, 8, 8)[3] == s.space_asteroid.a && texel(af, 0, 0)[3] == 0);
        bool fringe = false;
        uint8_t max_alpha = 0;
        for (uint32_t y = 0; y < 16; ++y)
            for (uint32_t x = 0; x < 16; ++x) {
                const uint8_t* t = texel(af, x, y);
                max_alpha = std::max(max_alpha, t[3]);
                fringe = fringe || (t[3] > 0 && t[0] > s.space_asteroid.r);  // towards the lighter border colour
            }
        CHECK2(fringe && max_alpha <= std::max(s.space_asteroid.a, s.space_asteroid_border.a));
        CHECK2(texel(af, 8, 0)[3] == 0 && texel(af, 15, 8)[3] == 0);  // 875 / 937 units out: nothing
        // Fully fogged: the field stays visible over the fog (lighter than the FOW colour, more opaque than the fog alone).
        const std::vector<uint8_t> fogged(16 * 16, 0);
        RadarImage ff;
        ff.build(16, {}, 0, 0, fogged, 16, 16, s.space_fow, paint);
        CHECK2(texel(ff, 8, 8)[0] > 70 && texel(ff, 8, 8)[3] > s.space_fow.a && texel(ff, 0, 0)[0] == s.space_fow.r &&
               texel(ff, 0, 0)[3] == s.space_fow.a);
        // #2247: two fields with a small gap run together on a coarse grid and stay apart at the radar's size on screen.
        const RadarField pair[2] = {{-120.0f, 0.0f, 100.0f}, {120.0f, 0.0f, 100.0f}};
        paint.fields = pair;
        const auto gap_alpha = [&](uint32_t size) { return radar_field_layer(paint, size)[(static_cast<size_t>(size) / 2 * size + size / 2) * 4 + 3]; };
        CHECK2(gap_alpha(32) > 0 && gap_alpha(320) == 0);
        // radar_field_layer alone: transparent without fields.
        CHECK2(radar_field_layer(RadarFieldPaint{}, 4) == std::vector<uint8_t>(64, 0));
    }
    // map1 t02 (MAP1_RADAR_TERRAIN_RE): biome blocks by map environment index, the per-cell class order, and the land picture
    // over a 3 x 2 cell grid (20-unit cells, index (coord + 10) / 20) on a 4 x 4 radar over the box [-10, 70] x [-30, 50].
    // #69 t04: retail's texel row 0 is the max-Y edge, sampled at max_y - h * t / H; in RadarImage rows (row 0 = min y) row r
    // samples min_y + h * (r + 1) / H, so the top row reads max_y. Columns sample min_x + w * col / W.
    {
        CHECK2(radar_biome(0) == "TEMPERATE" && radar_biome(6) == "URBAN" && radar_biome(7) == "SPACE" && radar_biome(8).empty());
        CHECK2(radar_cell_class(0x20u | 0x2u | 0x4u, false) == Passability::Water && radar_cell_class(0x1u, true) == Passability::Water);
        CHECK2(radar_cell_class(0x2u | 0x4u | 0x100u, false) == Passability::Steep);
        CHECK2(radar_cell_class(0x4u | 0x80u | 0x100u | 0x8u, false) == Passability::Obstacle);
        CHECK2(radar_cell_class(0x80u | 0x100u, false) == Passability::InfantryOnly);
        CHECK2(radar_cell_class(0x100u | 0x10u, false) == Passability::Impassable);
        CHECK2(radar_cell_class(0x8u, false) == Passability::Wall && radar_cell_class(0x10u, false) == Passability::Wall);
        CHECK2(radar_cell_class(0x40u, false) == Passability::Clear && radar_cell_class(0u, false) == Passability::Clear);
        const uint32_t cells[6] = {0x1u, 0x2u, 0x20u, 0x4u, 0x1u, 0x8u};  // row 0 (y 0): clear, steep, water; row 1: obstacle, clear, wall
        RadarTerrainSource src;
        src.cells = cells;
        src.gw = 3;
        src.gh = 2;
        const std::vector<uint8_t> px = radar_terrain_rgba(src, temp, 4, -10.0f, -30.0f, 70.0f, 50.0f);
        CHECK2(px.size() == 64);
        const auto at = [&](uint32_t col, uint32_t row) { return Rgba8{px[(row * 4 + col) * 4], px[(row * 4 + col) * 4 + 1],
                                                                        px[(row * 4 + col) * 4 + 2], px[(row * 4 + col) * 4 + 3]}; };
        // texel (col, row) samples world (-10 + 20 col, -30 + 20 (row + 1)), clamped to [-9.999, 59.999] x [-29.999, 39.999]
        CHECK2(at(0, 0) == temp[static_cast<size_t>(Passability::Clear)] && at(1, 0) == temp[static_cast<size_t>(Passability::Steep)] &&
               at(2, 0) == temp[static_cast<size_t>(Passability::Water)]);
        CHECK2(at(0, 1) == temp[static_cast<size_t>(Passability::Obstacle)] && at(2, 1) == temp[static_cast<size_t>(Passability::Wall)]);
        CHECK2(at(3, 0).a == 0 && at(0, 2).a == 0);  // outside the grid: transparent
        // The water surface (column 2 and on) overrides the cell bits. The playable box and the object footprints come in the
        // cells themselves (game::radar_land_terrain, alamo_game_session_tests radar_feed_test).
        src.water = [](float x, float) { return x >= 25.0f; };
        const std::vector<uint8_t> px2 = radar_terrain_rgba(src, temp, 4, -10.0f, -30.0f, 70.0f, 50.0f);
        const Rgba8 c00{px2[0], px2[1], px2[2], px2[3]};
        const Rgba8 c11{px2[(1 * 4 + 1) * 4], px2[(1 * 4 + 1) * 4 + 1], px2[(1 * 4 + 1) * 4 + 2], px2[(1 * 4 + 1) * 4 + 3]};
        const Rgba8 c21{px2[(1 * 4 + 2) * 4], px2[(1 * 4 + 2) * 4 + 1], px2[(1 * 4 + 2) * 4 + 2], px2[(1 * 4 + 2) * 4 + 3]};
        CHECK2(c00 == temp[static_cast<size_t>(Passability::Clear)] && c11 == temp[static_cast<size_t>(Passability::Clear)] &&
               c21 == temp[static_cast<size_t>(Passability::Water)]);  // cells (0, 0), (1, 1), (2, 1)
        // #320 (0x359bc1): with the camera box x in [0, 40] (y unbounded), the in-grid texels of column 2 (x 30) keep their
        // class, column 0 (x -10) turns opaque black, and an off-grid texel stays transparent.
        src.water = nullptr;
        src.has_box = true;
        src.box_cx = 20.0f;
        src.box_cy = 10.0f;
        src.box_hx = 20.0f;
        src.box_hy = 1000.0f;
        const std::vector<uint8_t> px3 = radar_terrain_rgba(src, temp, 4, -10.0f, -30.0f, 70.0f, 50.0f);
        const auto at3 = [&](uint32_t col, uint32_t row) { return Rgba8{px3[(row * 4 + col) * 4], px3[(row * 4 + col) * 4 + 1],
                                                                         px3[(row * 4 + col) * 4 + 2], px3[(row * 4 + col) * 4 + 3]}; };
        CHECK2(at3(0, 0) == (Rgba8{0, 0, 0, 255}) && at3(1, 0) == temp[static_cast<size_t>(Passability::Steep)] &&
               at3(2, 0) == temp[static_cast<size_t>(Passability::Water)] && at3(3, 0).a == 0);
    }
    // Events.
    RadarEvents ev;
    ev.add(s, "Default_Click", 10, 20);
    ev.add(s, "Interdict_Activated", 0, 0);
    ev.add(s, "Interdict_Activated", 5, 5);  // single instance: replaces
    CHECK2(ev.items().size() == 2);
    ev.update(0.5f);
    CHECK2(ev.items().size() == 2);
    ev.update(0.5f);
    CHECK2(ev.items().size() == 1 && ev.items()[0].type == "Interdict_Activated" && near2(ev.items()[0].x, 5));
    ev.remove(ev.items()[0].id);
    CHECK2(ev.items().empty());
    // Story blips (Lua Add_Radar_Blip / Remove_Radar_Blip): persistent named markers, upserted by case-insensitive name,
    // never expired by update(), untouched by single-instance event replacement.
    {
        RadarEvents mk;
        const uint32_t m1 = mk.set_marker("starbase_01_blip", 1, 2);
        mk.set_marker("objective_blip", 3, 4);
        CHECK2(mk.set_marker("STARBASE_01_BLIP", 10, 20) == m1 && mk.items().size() == 2);  // upsert: same id, new place
        CHECK2(near2(mk.items()[0].x, 10) && near2(mk.items()[0].y, 20) && mk.items()[0].marker && mk.items()[0].persistent);
        mk.add(s, "Interdict_Activated", 0, 0);
        mk.add(s, "Interdict_Activated", 5, 5);  // replaces the event, not a marker
        CHECK2(mk.items().size() == 3);
        mk.update(100.0f);
        CHECK2(mk.items().size() == 3 && mk.items()[0].age >= 100.0f);  // the event is persistent too; markers stay
        CHECK2(mk.marker_names().size() == 2 && mk.marker_names()[1] == "objective_blip");
        CHECK2(mk.remove_marker("Objective_Blip") && !mk.remove_marker("objective_blip") && mk.items().size() == 2);
        CHECK2(!mk.remove_marker("Interdict_Activated") && mk.items().size() == 2);  // events are not markers
    }
    {  // #320 (0x315c40): the pulse falls from 255 at 1024 / s, reflects at 0 and turns again at 255
        RadarEvents p;
        p.set_marker("b", 0, 0);
        p.update(0.125f);
        CHECK2(near2(p.items()[0].pulse, 127.0f) && !p.items()[0].rising);
        p.update(0.25f);  // 127 - 256 = -129 -> 129, rising
        CHECK2(near2(p.items()[0].pulse, 129.0f) && p.items()[0].rising);
        p.update(0.25f);  // 129 + 256 -> 255 (clamped), falling again
        CHECK2(near2(p.items()[0].pulse, 255.0f) && !p.items()[0].rising);
        RadarEvents q;
        q.add(s, "Default_Click", 0, 0);
        q.update(0.125f);
        CHECK2(q.items()[0].pulse == 255.0f);  // only story blips pulse
    }
    {  // #479 (RADAR_BLIPS_AND_BOX §3, 0x2de700 [H]): the base-under-attack ping pulses as a story blip, stays 4 s, has no name
        RadarEvents bp;
        bp.set_marker("objective_blip", 1, 1);
        bp.ping(300, 400, 4.0f);
        CHECK2(bp.items().size() == 2 && bp.items()[1].marker && !bp.items()[1].persistent && near2(bp.items()[1].x, 300));
        CHECK2(bp.marker_names().size() == 1 && !bp.remove_marker(""));  // not reachable by name
        bp.update(0.125f);
        CHECK2(near2(bp.items()[1].pulse, 127.0f));
        bp.update(3.8f);
        CHECK2(bp.items().size() == 2);
        bp.update(0.1f);  // 4.025 s: gone; the story blip stays
        std::printf("  base attack ping: expired after 4 s, %zu item left\n", bp.items().size());
        CHECK2(bp.items().size() == 1 && bp.items()[0].type == "objective_blip");
    }
    {  // #320 (0x35f140): the land radar rect is the square about the camera box
        RadarFieldPaint sq = radar_square_box(0.0f, 0.0f, 200.0f, 100.0f);
        CHECK2(near2(sq.min_x, 0.0f) && near2(sq.max_x, 200.0f) && near2(sq.min_y, -50.0f) && near2(sq.max_y, 150.0f));
        // The fog grid covers only the box: sampled by world point, the strip rows (y -25, 125) get no fog, the box rows do.
        sq.fog_box = true;
        sq.fog_max_x = 200.0f;
        sq.fog_max_y = 100.0f;
        RadarImage fog_img;
        const uint8_t fog_vis[1] = {0};  // unseen everywhere
        fog_img.build(4, {}, 0, 0, fog_vis, 1, 1, Rgba8{0, 0, 0, 200}, sq);
        const auto alpha_at = [&](uint32_t row) { return fog_img.rgba()[(static_cast<size_t>(row) * 4 + 1) * 4 + 3]; };
        // image rows run north (max y) to south: row 0 = y 125 (strip), rows 1 / 2 = y 75 / 25 (box), row 3 = y -25 (strip)
        CHECK2(alpha_at(0) == 0 && alpha_at(1) == 200 && alpha_at(2) == 200 && alpha_at(3) == 0);
    }
    {  // #1143: the fog comes in the FowGrid's row order (row 0 = the max-y edge). A fog grid that sees only its north-west
       // quarter (the player's corner at The Maw) clears the image's top-left and lays Space_FOW_Color over its bottom-left,
       // on the space path (the grid spans the image) and on the land path (fog_box, sampled by world point).
        std::vector<uint8_t> nw(8 * 8, 0);
        for (uint32_t r = 0; r < 4; ++r)
            for (uint32_t c = 0; c < 4; ++c) nw[r * 8 + c] = 255;
        const auto alpha = [](const RadarImage& im, uint32_t x, uint32_t y) { return im.rgba()[(static_cast<size_t>(y) * im.width() + x) * 4 + 3]; };
        RadarImage space_img;
        space_img.build(16, {}, 0, 0, nw, 8, 8, s.space_fow);
        std::printf("  fog rows: space top-left a=%u, bottom-left a=%u\n", alpha(space_img, 2, 2), alpha(space_img, 2, 13));
        CHECK2(alpha(space_img, 2, 2) == 0 && alpha(space_img, 2, 13) == s.space_fow.a && alpha(space_img, 13, 2) == s.space_fow.a);
        RadarFieldPaint box;
        box.min_x = box.min_y = -1000;
        box.max_x = box.max_y = 1000;
        box.fog_box = true;
        box.fog_min_x = box.fog_min_y = -1000;
        box.fog_max_x = box.fog_max_y = 1000;
        RadarImage land_img;
        land_img.build(16, {}, 0, 0, nw, 8, 8, Rgba8{0, 0, 0, 200}, box);
        CHECK2(alpha(land_img, 2, 2) == 0 && alpha(land_img, 2, 13) == 200);
    }
    // Mapping.
    RadarView rv;
    rv.center = {-400, -290};
    rv.size = {175, 175};
    rv.min_x = -1000;
    rv.max_x = 1000;
    rv.min_y = -500;
    rv.max_y = 500;
    const Vec2f c = rv.to_canvas(500, 250);
    CHECK2(near2(c.x, -400 + 0.25f * 175) && near2(c.y, -290 + 0.25f * 175) && rv.inside(c));
    const Vec2f w = rv.to_world(c);
    CHECK2(near2(w.x, 500, 0.1f) && near2(w.y, 250, 0.1f));
    const Vec2f clamped = rv.to_world({1000, 1000});
    CHECK2(near2(clamped.x, 1000) && near2(clamped.y, 500) && !rv.inside({1000, 1000}));
    const auto fp = camera_footprint(top_view2(1024, 768), 0.0f);
    CHECK2(fp[0].x < 0 && fp[0].y > 0 && fp[2].x > 0 && fp[2].y < 0 && near2(fp[0].x, -fp[1].x, 1.0f));
}

// ------------------------------------------------------------------------------------------- markers
void test_markers() {
    const HudCanvas cv = HudCanvas::make(1024, 768);
    const View v = top_view2(1024, 768);
    HudDrawList dl;
    HudWaypointLine line;
    line.points = {{0, 0, 0}, {200, 0, 0}, {200, 200, 0}};
    const uint32_t dots = add_waypoint_lines(dl, cv, v, std::span<const HudWaypointLine>(&line, 1));
    CHECK2(dots > 10 && dl.items(0, HudList::Alpha).size() == dots);
    {  // #727 the land dashes (0x3e240 / 0x3e9e0): 5 on, 5 off in world units, the pattern shifted by the scroll phase
        const auto d0 = waypoint_dashes(100.0f, 5.0f, 5.0f, 0.0f);
        CHECK2(d0.size() == 10 && near2(d0[0].first, 0.0f) && near2(d0[0].second, 5.0f) && near2(d0[9].first, 90.0f));
        const auto d1 = waypoint_dashes(100.0f, 5.0f, 5.0f, 7.5f);  // the first and last dashes clipped by the ends
        CHECK2(d1.size() == 11 && near2(d1[0].first, 0.0f) && near2(d1[0].second, 2.5f) && near2(d1[1].first, 7.5f) &&
               near2(d1[10].second, 100.0f));
        CHECK2(waypoint_dashes(100.0f, 5.0f, 5.0f, 17.5f).size() == 11 && waypoint_dashes(100.0f, 5.0f, 5.0f, 2.5f).size() == 10 && waypoint_dashes(100.0f, 0.0f, 5.0f, 0.0f).empty());
        HudWaypointLine dash = line;
        dash.points = {{0, 0, 0}, {100, 0, 0}};
        dash.dash_world = 5.0f;
        dash.gap_world = 5.0f;
        HudDrawList dd;
        CHECK2(add_waypoint_lines(dd, cv, v, std::span<const HudWaypointLine>(&dash, 1)) == 10 &&
               dd.items(0, HudList::Alpha).size() == 10 && dd.items(0, HudList::Alpha)[0].has_corners);
        // Over a corner the pattern carries on: 7 + 10 units give the dashes 0..5 and 10..15 (the second on the far leg).
        dash.points = {{0, 0, 0}, {7, 0, 0}, {7, 10, 0}};
        HudDrawList dc;
        CHECK2(add_waypoint_lines(dc, cv, v, std::span<const HudWaypointLine>(&dash, 1)) == 2);
        // A dash over the corner is split in two: 3 + 10 units give 0..3 | 0..2 (one dash), then 7..12 on the far leg.
        dash.points = {{0, 0, 0}, {3, 0, 0}, {3, 10, 0}};
        HudDrawList ds;
        CHECK2(add_waypoint_lines(ds, cv, v, std::span<const HudWaypointLine>(&dash, 1)) == 3);
        // No gap: one dash after another; a negative gap counts as none; a tiny period is capped.
        CHECK2(waypoint_dashes(20.0f, 5.0f, 0.0f, 0.0f).size() == 4 && waypoint_dashes(20.0f, 5.0f, -3.0f, 0.0f).size() == 4);
        CHECK2(waypoint_dashes(100.0f, 1e-7f, 0.0f, 0.0f).size() <= kMaxWaypointDashes);
    }
    {  // path lines: one solid free quad per segment, kPathLineWidthPx wide, drawn with the given corners
        HudDrawList dl2;
        HudWaypointLine pl = line;
        pl.width_px = kPathLineWidthPx * 4.0f;
        const uint32_t segs = add_waypoint_lines(dl2, cv, v, std::span<const HudWaypointLine>(&pl, 1));
        const auto qs = dl2.items(0, HudList::Alpha);
        CHECK2(segs == 2 && qs.size() == 2 && qs[0].has_corners && qs[1].has_corners);
        float ax = 0, ay = 0, bx = 0, by = 0;
        CHECK2(project(v, line.points[0], ax, ay) && project(v, line.points[1], bx, by));
        const Vec2f a = cv.pixel_to_canvas(ax, ay), b = cv.pixel_to_canvas(bx, by);
        const auto& c = qs[0].corners;  // the corner pairs straddle the segment ends, 4 px apart (768 lines: scale 1)
        CHECK2(near2(0.5f * (c[0].x + c[3].x), a.x, 0.01f) && near2(0.5f * (c[0].y + c[3].y), a.y, 0.01f));
        CHECK2(near2(0.5f * (c[1].x + c[2].x), b.x, 0.01f) && near2(0.5f * (c[1].y + c[2].y), b.y, 0.01f));
        const float wx = (c[0].x - c[3].x) / cv.units_per_pixel_x, wy = (c[0].y - c[3].y) / cv.units_per_pixel_y;
        CHECK2(near2(std::sqrt(wx * wx + wy * wy), 4.0f, 0.01f));
        std::vector<HudVertex> vb;
        std::vector<uint32_t> ib;
        std::vector<HudDrawList::Batch> bb;
        dl2.build_geometry(0, HudList::Alpha, vb, ib, bb);
        CHECK2(vb.size() == 8 && ib.size() == 12 && vb[2].x == c[2].x && vb[2].y == c[2].y);
        // Same winding as a plain quad (top-left, top-right, bottom-right, bottom-left): the signed area agrees.
        auto area = [](const HudVertex* q) {
            float s = 0.0f;
            for (int i = 0; i < 4; ++i) s += q[i].x * q[(i + 1) % 4].y - q[(i + 1) % 4].x * q[i].y;
            return s;
        };
        HudDrawList plain;
        HudQuad pq;
        pq.min = {0, 0};
        pq.max = {10, 10};
        plain.add(0, HudList::Alpha, pq);
        std::vector<HudVertex> pv;
        std::vector<uint32_t> pi;
        std::vector<HudDrawList::Batch> pb;
        plain.build_geometry(0, HudList::Alpha, pv, pi, pb);
        CHECK2(pv.size() == 4 && (area(vb.data()) > 0.0f) == (area(pv.data()) > 0.0f) && (area(vb.data() + 4) > 0.0f) == (area(pv.data()) > 0.0f));
    }
    {  // remaining_route: the line starts at the unit and skips the travelled path points
        const std::vector<Vec3> path = {{0, 0, 0}, {100, 0, 0}, {100, 100, 0}, {200, 100, 0}};
        const std::vector<Vec3> r = remaining_route({100, 40, 5}, path, {200, 100, 0});
        CHECK2(r.size() == 3 && r[0].z == 5 && r[1].x == 100 && r[1].y == 100 && r[2].x == 200);
        const std::vector<Vec3> s = remaining_route({10, 1, 0}, path, {200, 100, 0});
        CHECK2(s.size() == 4 && s[1].x == 100 && s[1].y == 0);
        const std::vector<Vec3> on = remaining_route({100, 0, 0}, path, {200, 100, 0});  // on a waypoint: past it
        CHECK2(on.size() == 3 && on[1].y == 100);
        const std::vector<Vec3> end = remaining_route({250, 100, 0}, path, {200, 100, 0});
        CHECK2(end.size() == 2 && end[1].x == 200);
        const std::vector<Vec3> none = remaining_route({0, 0, 0}, {}, {50, 60, 0});
        CHECK2(none.size() == 2 && none[1].x == 50 && none[1].y == 60);
    }
    const data::XmlDocument gc = data::XmlDocument::parse(std::string_view(R"(<GameConstants>
      <GUI_Move_Command_Ack_Effect> GUI_Move_Command_Particle </GUI_Move_Command_Ack_Effect>
      <GUI_Attack_Move_Command_Ack_Effect> GUI_Attack_Move_Command_Particle </GUI_Attack_Move_Command_Ack_Effect>
      <GUI_Movement_Double_Click_Radar_Event_Name> Default_Double_Click </GUI_Movement_Double_Click_Radar_Event_Name>
      <GUI_Move_Acknowledge_Scale_Land> 1.0 </GUI_Move_Acknowledge_Scale_Land><GUI_Move_Acknowledge_Scale_Space> 5.0 </GUI_Move_Acknowledge_Scale_Space>
      <HardPoint_Target_Reticle_Enemy_Screen_Size> 0.03 </HardPoint_Target_Reticle_Enemy_Screen_Size>
      <HardPoint_Target_Reticle_Enemy_Texture> HARD_POINT_ENGINE, I_Hard_Point_Reticle_Engines </HardPoint_Target_Reticle_Enemy_Texture>
      <HardPoint_Target_Reticle_Enemy_Tracked_Texture> HARD_POINT_ENGINE, I_Hard_Point_Reticle_Engines_Tracked </HardPoint_Target_Reticle_Enemy_Tracked_Texture>
      <HardPoint_Target_Reticle_Friendly_Repairing_Texture> HARD_POINT_ENGINE, I_Hard_Point_Reticle_Engines_Repair </HardPoint_Target_Reticle_Friendly_Repairing_Texture>
      <HardPoint_Target_Reticle_Enemy_Texture> HARD_POINT_WEAPON_LASER, I_Hard_Point_Reticle_Weapons </HardPoint_Target_Reticle_Enemy_Texture>
      </GameConstants>)"));
    MoveAckConfig mc;
    mc.parse(gc.root());
    MoveAcks acks;
    const MoveAckRequest req = acks.add(mc, MoveAckKind::AttackMove, {50, 50, 0}, false);
    CHECK2(req.effect == "GUI_Attack_Move_Command_Particle" && near2(req.scale, 5.0f) && req.radar_event == "Default_Attack_Click");
    const MoveAckRequest r2 = acks.add(mc, MoveAckKind::DoubleClick, {0, 0, 0}, true);
    CHECK2(r2.radar_event == "Default_Double_Click" && near2(r2.scale, 1.0f) && acks.size() == 2);
    HudDrawList dl2;
    CHECK2(acks.draw(dl2, cv, v) == 24);
    acks.update(1.0f);
    CHECK2(acks.size() == 0);
    ReticleTable rt;
    rt.parse(gc.root());
    CHECK2(rt.size() == 4 && near2(rt.enemy_screen_size, 0.03f));
    HudHardPoint hp;
    hp.position = {0, 0, 0};
    hp.type = "Hard_Point_Engine";
    CHECK2(rt.texture(hp) == "I_Hard_Point_Reticle_Engines");
    hp.tracked = true;
    CHECK2(rt.texture(hp) == "I_Hard_Point_Reticle_Engines_Tracked");
    hp.enemy = false;
    hp.repairing = true;
    CHECK2(rt.texture(hp) == "I_Hard_Point_Reticle_Engines_Repair");
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    atlas.add({"I_Hard_Point_Reticle_Weapons.tga", 0, 0, 32, 32, true});
    const HudHardPoint pts[2] = {{{0, 0, 0}, "HARD_POINT_WEAPON_LASER", true, false, false, false},
                                 {{100, 0, 0}, "HARD_POINT_UNKNOWN", true, false, false, false}};
    HudDrawList dl3;
    CHECK2(add_hardpoint_reticles(dl3, atlas, cv, v, rt, pts) == 2);
    const auto q = dl3.items(1, HudList::Alpha);
    CHECK2(q.size() == 1 + 8 && near2(q[0].max.x - q[0].min.x, 0.03f * 1024.0f) && near2(q[0].max.y - q[0].min.y, 0.04f * 768.0f) &&
           q[0].page == kHudPageAtlas);
    // Playtest: the vanilla reticle textures are stand-alone DDS files - the image-page resolver draws them ("<name>.tga"
    // first, then the bare name); unresolved ones keep the corner outline.
    {
        ReticleTable rt2;
        rt2.set("ENEMY", "HARD_POINT_SHIELD_GENERATOR", "I_Hard_Point_Reticle_Shield_Gen");
        rt2.set("ENEMY", "HARD_POINT_ENGINE", "I_Hard_Point_Reticle_Engines");
        std::vector<std::string> asked;
        const GuiImageResolver images = [&](std::string_view n) {
            asked.emplace_back(n);
            GuiImage g;
            if (n == "I_Hard_Point_Reticle_Shield_Gen.tga") {
                g.valid = true;
                g.page = static_cast<uint16_t>(kHudPageImageBase + 3);
                g.size = {64, 64};
            }
            return g;
        };
        HudHardPoint a, b;
        a.position = {0, 0, 0};
        a.type = "HARD_POINT_SHIELD_GENERATOR";
        b.position = {100, 0, 0};
        b.type = "HARD_POINT_ENGINE";
        const HudHardPoint p2[2] = {a, b};
        HudDrawList dl4;
        CHECK2(add_hardpoint_reticles(dl4, atlas, cv, v, rt2, p2, 1, &images) == 2);
        const auto q4 = dl4.items(1, HudList::Alpha);
        CHECK2(q4.size() == 1 + 8 && q4[0].page == kHudPageImageBase + 3 && near2(q4[0].max.x - q4[0].min.x, 0.03f * 1024.0f));
        CHECK2(q4[0].color == (Rgba8{32, 255, 32, 255}));  // full health: green
        CHECK2(asked.size() == 3 && asked[0] == "I_Hard_Point_Reticle_Shield_Gen.tga" &&
               asked[1] == "I_Hard_Point_Reticle_Engines.tga" && asked[2] == "I_Hard_Point_Reticle_Engines");
        // Hover filter: parent 0 always, otherwise only the hovered ship's points (a selected one gets none).
        HudHardPoint c = a, d = a, e = a;
        c.parent = 7;
        d.parent = 8;
        e.parent = 9;
        const HudHardPoint all[4] = {a, c, d, e};
        HudUnit u7, u8, u9;
        u7.id = 7;
        u7.hovered = true;
        u8.id = 8;
        u8.selected = true;
        u9.id = 9;
        const HudUnit units[3] = {u9, u8, u7};
        const std::vector<HudHardPoint> shown = filter_hardpoints(all, units);
        CHECK2(shown.size() == 2 && shown[0].parent == 0 && shown[1].parent == 7);  // hover only (HUD_GAPS §1.1)
        CHECK2(filter_hardpoints(all, {}).size() == 1);
        {  // R5 stealth (ABILITY_VISUALS 1.4): no reticles on a hovered hostile stealthed ship
            HudUnit s7 = u7;
            s7.stealthed = true;
            const HudUnit su[3] = {u9, u8, s7};
            const std::vector<HudHardPoint> hidden = filter_hardpoints(all, su);
            CHECK2(hidden.size() == 1 && hidden[0].parent == 0);
        }
        // Health tint, flash (half size on the "on" phase: frames 0-2, 6-8, ... of 60 at 30 fps) and the hit test.
        HudHardPoint t = a;
        t.health = 0.5f;
        CHECK2(reticle_tint(t) == (Rgba8{255, 255, 32, 255}));
        t.health = 0.2f;
        CHECK2(reticle_tint(t) == (Rgba8{255, 32, 32, 255}));
        t.disabled = true;
        CHECK2(reticle_tint(t) == (Rgba8{128, 128, 128, 255}));
        t.flash_start = 10.0;
        CHECK2(reticle_flash_on(t, 10.01) && !reticle_flash_on(t, 10.0 + 4.0 / 30.0) && reticle_flash_on(t, 10.0 + 6.5 / 30.0) &&
               !reticle_flash_on(t, 12.5) && !reticle_flash_on(t, 9.0));
        CHECK2(near2(reticle_size(t, rt2, cv, 10.01).x, 0.015f * 1024.0f) && near2(reticle_size(t, rt2, cv, 13.0).x, 0.03f * 1024.0f));
        float rx = 0, ry = 0;
        CHECK2(project(v, b.position, rx, ry));
        CHECK2(reticle_at(cv, v, rt2, p2, rx + 2.0f, ry - 2.0f) == 1 && reticle_at(cv, v, rt2, p2, 0.0f, 0.0f) == -1);
    }
    // Hover pick by bounding sphere (pick_hud_unit): the first sphere the cursor ray enters; neutral units optional.
    {
        float sx = 0, sy = 0;
        CHECK2(project(v, Vec3{0, 0, 0}, sx, sy));
        HudUnit n0, n1, n2;
        n0.id = 3;
        n0.position = {0, 0, 0};
        n0.radius = 40.0f;
        n0.owner = -1;
        n1.id = 4;
        n1.position = {2000, 0, 0};
        n1.radius = 40.0f;
        n1.owner = 1;
        n2.id = 5;
        n2.position = {0, 0, 0};
        n2.radius = 20.0f;
        n2.owner = 1;
        const HudUnit us[3] = {n1, n0, n2};
        const auto px = static_cast<int32_t>(sx), py = static_cast<int32_t>(sy);
        const std::optional<size_t> h1 = pick_hud_unit(us, v, px, py);
        CHECK2(h1 && us[*h1].id == 3);  // the larger sphere is entered first
        const std::optional<size_t> h2 = pick_hud_unit(us, v, px, py, true);
        CHECK2(h2 && us[*h2].id == 5);
        CHECK2(!pick_hud_unit(us, v, 0, 0));
    }
}

// HUD_GAPS §5: c_button00..05 are never hidden, only enabled / disabled from the own selection's capabilities; a Lua
// GUI_Component_* call (mods) overrides the engine state.
void test_order_buttons() {
    std::string xml = "<CommandBarComponents>";
    for (int i = 0; i < 6; ++i)
        xml += "<CommandBarComponent Name=\"c_button0" + std::to_string(i) +
               "\"><Type>Button</Type><Blank_Texture_Name>i_button_back_new.tga</Blank_Texture_Name>"
               "<Disabled_Texture_Name>i_button_disabled.tga</Disabled_Texture_Name></CommandBarComponent>";
    xml += "</CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "orders.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    auto state = [&](int i) { return hud.buttons().find_state(static_cast<uint32_t>(t.find("c_button0" + std::to_string(i)))); };
    auto enabled = [&](int i) {
        const ButtonRuntime* r = state(i);
        return r && !r->hidden && !r->disabled;
    };
    auto shown = [&](int i) { return state(i) && !state(i)->hidden; };
    // Empty selection: all six shown and disabled.
    hud.build(fr, {}, {});
    for (int i = 0; i < 6; ++i) CHECK2(shown(i) && !enabled(i));
    CHECK2(hud.stats().buttons == 6);
    // Can move but not attack (e.g. a transport): attack off, the rest on.
    fr.order_buttons.can_move = true;
    hud.build(fr, {}, {});
    CHECK2(!enabled(0) && enabled(1) && enabled(2) && enabled(3) && enabled(4) && enabled(5));
    // Can attack but not move (e.g. a turret): attack, attack-move, guard on; move / waypoint / stop off.
    fr.order_buttons = {};
    fr.order_buttons.can_attack = true;
    hud.build(fr, {}, {});
    CHECK2(enabled(0) && enabled(1) && !enabled(2) && !enabled(3) && !enabled(4) && enabled(5));
    // Locked controls: all disabled, still shown.
    fr.order_buttons.can_move = true;
    fr.order_buttons.controls_locked = true;
    hud.build(fr, {}, {});
    for (int i = 0; i < 6; ++i) CHECK2(shown(i) && !enabled(i));
    for (uint32_t k = 0; k < 6; ++k) CHECK2(!order_button_enabled(k, fr.order_buttons));
    // A stray per-frame hidden flag no longer sticks; a mod's script override does.
    fr.order_buttons.controls_locked = false;
    hud.buttons().state(static_cast<uint32_t>(t.find("c_button02"))).hidden = true;
    hud.build(fr, {}, {});
    CHECK2(shown(2) && enabled(2));
    GuiScriptCall hide;
    hide.op = GuiScriptOp::ComponentVisibility;
    hide.args = {GuiScriptArg::of(std::string("c_button02")), GuiScriptArg::of(false)};
    GuiScriptCall dis;
    dis.op = GuiScriptOp::ComponentEnable;
    dis.args = {GuiScriptArg::of(std::string("c_button03")), GuiScriptArg::of(false)};
    CHECK2(apply_gui_script(hide, t, hud.buttons(), nullptr, 0.0) && apply_gui_script(dis, t, hud.buttons(), nullptr, 0.0));
    hud.build(fr, {}, {});
    CHECK2(!shown(2) && shown(3) && !enabled(3) && enabled(4) && hud.stats().buttons == 5);
}

// HUD_GAPS §9.2: b_special_weapon in land is the bombing-run button: never hidden, disabled from the feed,
// alternate icon 3, tooltip 3, the cooldown on the Build_Texture_Name dial; a frame without the land feed leaves it alone.
void test_bombing_run_button() {
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"b_special_weapon\"><Type>Button</Type><Disabled>True</Disabled>"
        "<Blank_Texture_Name>i_button_back_new.tga</Blank_Texture_Name>"
        "<Icon_Alternate_Texture_Name>ion.tga, hyper.tga, turret.tga, i_button_command_bar_bombing_run.tga</Icon_Alternate_Texture_Name>"
        "<Disabled_Texture_Name>i_button_disabled.tga</Disabled_Texture_Name><Build_Texture_Name>i_button_build.tga</Build_Texture_Name>"
        "<Tooltip_Text>A, B, C, TEXT_TOOLTIP_BOMBRUN_BUTTON, E</Tooltip_Text></CommandBarComponent></CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "bomb.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    const auto ci = static_cast<uint32_t>(t.find("b_special_weapon"));
    // No land feed (space): the component keeps its data state (Disabled True), no dial.
    hud.build(fr, {}, {});
    const ButtonRuntime* r = hud.buttons().find_state(ci);
    CHECK2(!r || (r->disabled && r->build_fill < 0.0f && r->icon_override.empty()));
    // Land, ready: enabled, icon 3, tooltip 3, no dial.
    fr.bombing_run.present = true;
    fr.bombing_run.disabled = false;
    hud.build(fr, {}, {});
    r = hud.buttons().find_state(ci);
    CHECK2(r && !r->hidden && !r->disabled && r->icon_override == "i_button_command_bar_bombing_run.tga" && r->tooltip_index == 3 && r->build_fill < 0.0f);
    // Cooldown: disabled with the dial (fraction x 100).
    fr.bombing_run.disabled = true;
    fr.bombing_run.dial = 0.25f;
    hud.build(fr, {}, {});
    r = hud.buttons().find_state(ci);
    CHECK2(r && !r->hidden && r->disabled && r->build_fill == 25.0f);
}

// #717 pb_switch / pb_switch_recharge (0x314360): hidden from init and without the land feed; shown with a record; ready ->
// enabled with Icon_Alternate_Texture_Name 0, else disabled with the Icon_Texture_Name; the bar takes the recharge.
void test_bombard_switch() {
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"pb_switch\"><Type>TextButton</Type>"
        "<Icon_Texture_Name>i_button_special_pb_switch_03.tga</Icon_Texture_Name>"
        "<Icon_Alternate_Texture_Name>i_button_special_pb_switch_00.tga</Icon_Alternate_Texture_Name></CommandBarComponent>"
        "<CommandBarComponent Name=\"pb_switch_recharge\"><Type>Bar</Type><Bar_Texture_Name>i_bar_control_wide.tga</Bar_Texture_Name>"
        "<Bar_Overlay_Name>i_button_special_pb_charge.tga</Bar_Overlay_Name><Smooth_Bar>True</Smooth_Bar></CommandBarComponent>"
        "</CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "pb.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    const auto sw = static_cast<uint32_t>(t.find("pb_switch")), bar = static_cast<uint32_t>(t.find("pb_switch_recharge"));
    auto hidden = [&](uint32_t ci) {
        const ButtonRuntime* r = hud.buttons().find_state(ci);
        return !r || r->hidden;
    };
    hud.build(fr, {}, {});  // no feed: hidden from init
    CHECK2(hidden(sw) && hidden(bar) && !hud.stats().bombard_bar);
    fr.bombard.present = true;  // land, no record
    hud.build(fr, {}, {});
    CHECK2(hidden(sw) && hidden(bar));
    fr.bombard.shown = true;  // recharging
    fr.bombard.recharge = 0.4f;
    hud.build(fr, {}, {});
    const ButtonRuntime* r = hud.buttons().find_state(sw);
    CHECK2(r && !r->hidden && r->disabled && r->icon_override.empty() && !hidden(bar));
    fr.bombard.ready = true;
    fr.bombard.recharge = 1.0f;
    hud.build(fr, {}, {});
    r = hud.buttons().find_state(sw);
    CHECK2(r && !r->hidden && !r->disabled && r->icon_override == "i_button_special_pb_switch_00.tga");
    fr.bombard.shown = false;  // the record removed (Remove_Orbital_Bombardment)
    hud.build(fr, {}, {});
    CHECK2(hidden(sw) && hidden(bar) && !hud.stats().bombard_bar);
}

// #718 deathstar_switch (0x31acd0): hidden from init and while not shown; ready and not pressed -> enabled with
// Icon_Alternate_Texture_Name 0; not ready -> disabled with the Icon_Texture_Name; pressed -> disabled, the icon kept.
void test_tsw_switch() {
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"deathstar_switch\"><Type>TextButton</Type>"
        "<Icon_Texture_Name>i_button_special_deathstar_switch_03.tga</Icon_Texture_Name>"
        "<Icon_Alternate_Texture_Name>i_button_special_deathstar_switch_00.tga</Icon_Alternate_Texture_Name></CommandBarComponent>"
        "</CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "ds.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    const auto ci = static_cast<uint32_t>(t.find("deathstar_switch"));
    auto state = [&]() { return hud.buttons().find_state(ci); };
    hud.build(fr, {}, {});
    CHECK2(!state() || state()->hidden);
    fr.tsw.present = true;  // no TSW
    hud.build(fr, {}, {});
    CHECK2(state() && state()->hidden);
    fr.tsw.shown = true;  // arming
    hud.build(fr, {}, {});
    CHECK2(state() && !state()->hidden && state()->disabled && state()->icon_override.empty());
    fr.tsw.ready = true;
    hud.build(fr, {}, {});
    CHECK2(state() && !state()->disabled && state()->icon_override == "i_button_special_deathstar_switch_00.tga");
    fr.tsw.pressed = true;
    hud.build(fr, {}, {});
    CHECK2(state() && state()->disabled && state()->icon_override == "i_button_special_deathstar_switch_00.tga");
}

// #474 garrison_respawn_counter (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Garrison respawn counter"): hidden at -1; at
// 0.25 the icon plus the Build_Texture_Name dial at 25 %, centred 30 right and 60 down from the top-left corner.
void test_garrison_respawn_counter() {
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"garrison_respawn_counter\"><Type>Button</Type>"
        "<Icon_Texture_Name>i_button_skirmish_reinforcements.tga</Icon_Texture_Name>"
        "<Build_Texture_Name>i_button_build.tga</Build_Texture_Name></CommandBarComponent></CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "garrison.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas = stage2_atlas();
    atlas.add({"i_button_skirmish_reinforcements.tga", 220, 60, 40, 40, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    const auto ci = static_cast<uint32_t>(t.find("garrison_respawn_counter"));
    const Vec2f at{-0.5f * hud.canvas().width + 30.0f, 0.5f * hud.canvas().height - 60.0f};
    struct Seen {
        size_t quads = 0, dials = 0;
        float fill = -1.0f;
    };
    auto seen = [&]() {
        Seen s;
        for (uint32_t layer = 0; layer < 13; ++layer)
            for (const HudList list : {HudList::Alpha, HudList::Additive})
                for (const HudQuad& q : hud.draw_list().items(layer, list)) {
                    if (!near2(0.5f * (q.min.x + q.max.x), at.x) || !near2(0.5f * (q.min.y + q.max.y), at.y)) continue;
                    ++s.quads;
                    if (q.fill < 100.0f) {
                        ++s.dials;
                        s.fill = q.fill;
                    }
                }
        return s;
    };
    hud.build(fr, {}, {});  // -1: hidden, nothing drawn
    const Seen off = seen();
    const ButtonRuntime* r = hud.buttons().find_state(ci);
    CHECK2(r && r->hidden && off.quads == 0);
    fr.garrison_respawn = 0.25f;
    hud.build(fr, {}, {});
    const Seen on = seen();
    r = hud.buttons().find_state(ci);
    std::printf("garrison respawn counter: off %zu quads; 0.25 -> %zu quads, %zu dial at fill %.1f\n", off.quads, on.quads, on.dials,
                on.fill);
    CHECK2(r && !r->hidden && r->build_fill == 25.0f);
    // The icon and the i_button_build.tga dial over it, which covers the part still to come (100 - 25, as the build queue).
    CHECK2(on.quads >= 2 && on.dials == 1 && near2(on.fill, 75.0f));
}

void test_wing_buttons() {
    ComponentTable table;
    TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    CommandBar bar(CommandBar::Mode::Tactical);
    bar.bind(table, atlas, fonts, nullptr);
    bar.resize(1024, 768);
    WingButtons buttons;
    buttons.bind(bar);
    const HudWing wings[] = {{}, {U"BOMBERS", U"F3", 1, {7, 9}, false}};
    CHECK2(buttons.draw(bar, wings) == 1 && bar.hit_boxes().size() == 1);
    const int32_t hit = bar.hit_test(100, 344);
    CHECK2(hit >= 0);
    RoutedInput input;
    input.hud = {{HudPointerEvent::Kind::Click, Button::Left, hit, 100, 344}};
    std::vector<HudAction> actions;
    buttons.update(input, true, false, &actions);
    const auto* selected = actions.size() == 1 ? actions.front().as<hud_act::WingSelect>() : nullptr;
    CHECK2(selected && selected->wing == 1 && selected->ids == wings[1].ids && selected->shift && !selected->ctrl);
    bar.clear_frame();
    CHECK2(buttons.draw(bar, {}) == 0 && bar.hit_boxes().empty());
    buttons.update(input, false, true, &actions);
    CHECK2(actions.size() == 1);
}

// #477 tactical_sell (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Tactical sell"): the caption " TEXT_BUTTON_SELL <name>
// ($ <refund>) "; the button at the object's projected point, as wide as its text; a left click sends TacticalSell
// {object}; none without an open offer.
void test_tactical_sell_button() {
    CHECK2(sell_button_text(U"Sell", U"Turret", 150) == U" Sell Turret ($ 150) ");
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"tactical_sell\"><Type>TextButton</Type>"
        "<Icon_Texture_Name>i_sa_blank_button.tga</Icon_Texture_Name><Mouse_Over_Texture_Name>i_sa_blank_button_over.tga"
        "</Mouse_Over_Texture_Name><Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size>"
        "<Text_Color>255 212 11 255</Text_Color><Text_Outline>True</Text_Outline><Base_Layer>1</Base_Layer>"
        "</CommandBarComponent></CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "sell.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas = stage2_atlas();
    atlas.add({"i_sa_blank_button.tga", 0, 200, 40, 12, true});
    atlas.add({"i_sa_blank_button_over.tga", 48, 200, 40, 12, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    const int32_t ci = t.find("tactical_sell");
    CHECK2(ci >= 0 && hud.sell_component() == ci);

    CommandBar bar(CommandBar::Mode::Tactical);
    bar.bind(t, atlas, fonts, nullptr);
    bar.resize(1024, 768);
    TacticalSell offer;
    offer.bind(bar);
    std::vector<commands::EventData> orders;
    CHECK2(offer.draw(bar, {17, {512, 300}, U"Tower", 75}));
    CHECK2(bar.hit_test(512, 300) == ci);
    CHECK2(!offer.click({ci, Button::Right}, orders) && orders.empty());
    CHECK2(offer.click({ci}, orders) && orders.size() == 1 && orders[0] == commands::ev::tactical_sell(17));
    bar.clear_frame();
    CHECK2(!offer.draw(bar, {}) && bar.hit_boxes().empty());
    CHECK2(offer.click({ci}, orders) && orders.size() == 1);

    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    auto sell_box = [&]() -> const HudHitBox* {
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == ci) return &h;
        return nullptr;
    };
    auto click = [&](std::vector<commands::EventData>& out) {
        RoutedInput r;
        r.hover_component = ci;
        r.hud = {{HudPointerEvent::Kind::Press, Button::Left, ci, 0, 0}, {HudPointerEvent::Kind::Release, Button::Left, ci, 0, 0},
                 {HudPointerEvent::Kind::Click, Button::Left, ci, 0, 0}};
        std::vector<HudAction> acts;
        hud.update_input(r, false, false, 1.0, out, &acts);
    };
    hud.build(fr, {}, {});  // no offer: no button, a stale click sends nothing
    CHECK2(!hud.stats().sell_button && !sell_box());
    std::vector<commands::EventData> cmds;
    click(cmds);
    CHECK2(cmds.empty());
    fr.sell.object = 42;
    fr.sell.anchor_px = {512.0f, 300.0f};
    fr.sell.name = U"Turret";
    fr.sell.refund = 150;
    hud.build(fr, {}, {});
    const HudHitBox* hb = sell_box();
    const Vec2f at = hud.canvas().pixel_to_canvas(512.0f, 300.0f);
    // the caption (no text database: the key itself) measured in the component's font
    HudTextStyle st;
    st.font = fonts.component_font("EmpireAtWar-Medium", 6.0f, FontUse::Text, hud.canvas().font_height());
    const float text_w = measure_text_block(fonts, hud.canvas(), sell_button_text(U"TEXT_BUTTON_SELL", U"Turret", 150), 0.0f, st).width;
    CHECK2(hud.stats().sell_button && hb);
    if (hb) {
        std::printf("tactical sell button: centre (%.1f, %.1f), %.1f x %.1f (text %.1f wide)\n", 0.5f * (hb->min.x + hb->max.x),
                    0.5f * (hb->min.y + hb->max.y), hb->max.x - hb->min.x, hb->max.y - hb->min.y, text_w);
        CHECK2(near2(0.5f * (hb->min.x + hb->max.x), at.x) && near2(0.5f * (hb->min.y + hb->max.y), at.y));
        CHECK2(near2(hb->max.x - hb->min.x, text_w) && hb->max.y - hb->min.y >= 12.0f - 1e-3f);
    }
    click(cmds);
    CHECK2(cmds.size() == 1 && cmds[0].type() == commands::EventType::TacticalSell && cmds[0].u("object") == 42u);
    fr.sell.object = 0;  // the host closed it: gone, and a click on its old spot sends nothing
    hud.build(fr, {}, {});
    cmds.clear();
    click(cmds);
    CHECK2(!hud.stats().sell_button && !sell_box() && cmds.empty());
}

// #296 the ability palette (cs_ability_button / cs_ability_text, 0x307de0 / 0x2ff5a0 [H]): rows for the unit's first two
// abilities, row 0's button at the click + Offset (40, 0), row 1 Default_Offset.y (-22) lower, each name bar from
// Default_Offset.x (10) right of its button, as wide as the wider name + Size.x (10); a click on a row is that ability's
// button click over the unit; closed past 150 units from row 0's button or for a unit without an ability.
// #296 bribe_display (0x339): drawn at the cursor only for a cost above 0 (0x3e3f20), placed by 0x3ddee0 - right of and
// above the cursor by half its size + 20, moved left / down by its size + 40 at the right / bottom edge.
void test_bribe_display() {
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"bribe_display\"><Type>TextButton</Type>"
        "<Icon_Texture_Name>I_bribe.tga</Icon_Texture_Name><Font_Name>Arial</Font_Name><Font_Point_Size>7</Font_Point_Size>"
        "<Text_Color>64 255 64 255</Text_Color><Base_Layer>1</Base_Layer><Left_Justified>True</Left_Justified>"
        "<Text_Offset>-78 7</Text_Offset><Text_Offset2>47 7</Text_Offset2><No_Shell>True</No_Shell></CommandBarComponent>"
        "</CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "bribe.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas = stage2_atlas();
    atlas.add({"I_bribe.tga", 0, 200, 200, 40, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    auto icon_centre = [&](Vec2f& out) {
        for (const HudQuad& q : hud.draw_list().items(1, HudList::Alpha))
            if (std::fabs((q.max.x - q.min.x) - 200.0f) < 0.5f && std::fabs((q.max.y - q.min.y) - 40.0f) < 0.5f) {
                out = {0.5f * (q.min.x + q.max.x), 0.5f * (q.min.y + q.max.y)};
                return true;
            }
        return false;
    };
    auto texts = [&] { return hud.draw_list().items(1, HudList::Text).size(); };
    fr.cursor_px = {300.0f, 400.0f};
    hud.build(fr, {}, {});  // no cost: nothing
    Vec2f at{};
    CHECK2(!hud.stats().bribe_display && !icon_centre(at));
    fr.bribe_cost = 250;
    hud.build(fr, {}, {});
    CHECK2(hud.stats().bribe_display && icon_centre(at) && texts() > 0);
    const Vec2f cur = hud.canvas().pixel_to_canvas(300.0f, 400.0f);
    std::printf("bribe_display: cursor (%.1f, %.1f) -> centre (%.1f, %.1f)\n", cur.x, cur.y, at.x, at.y);
    CHECK2(near2(at.x, cur.x + 120.0f) && near2(at.y, cur.y + 40.0f));
    // the right edge: moved left by w + 40 (the box sits above the cursor, so the bottom-edge rule needs a box taller than
    // the gap; not reached here).
    fr.cursor_px = {1020.0f, 766.0f};
    const Vec2f c2 = hud.canvas().pixel_to_canvas(1020.0f, 766.0f);
    hud.build(fr, {}, {});
    CHECK2(icon_centre(at) && near2(at.x, c2.x + 120.0f - 240.0f));
    fr.bribe_cost = 0;  // a cost of 0 (Tactical_Bribe_Cost <= 1) shows nothing
    hud.build(fr, {}, {});
    CHECK2(!hud.stats().bribe_display);
}

void test_ability_palette() {
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"cs_ability_button\"><Type>TextButton</Type>"
        "<Mouse_Over_Texture_Name>i_special_border_button_mouseover.tga</Mouse_Over_Texture_Name>"
        "<Build_Texture_Name>i_button_sa_recharge.tga</Build_Texture_Name><Font_Name>Arial</Font_Name>"
        "<Font_Point_Size>8</Font_Point_Size><Base_Layer>5</Base_Layer><No_Shell>True</No_Shell><Offset>40 0</Offset>"
        "<Default_Offset>10 -22</Default_Offset></CommandBarComponent>"
        "<CommandBarComponent Name=\"cs_ability_text\"><Type>TextButton</Type>"
        "<Icon_Texture_Name>i_sa_blank_button.tga</Icon_Texture_Name><Mouse_Over_Texture_Name>i_sa_blank_button_over.tga"
        "</Mouse_Over_Texture_Name><Font_Name>Arial</Font_Name><Font_Point_Size>8</Font_Point_Size>"
        "<Text_Color>0 0 0 255</Text_Color><Text_Offset>4 0</Text_Offset><Base_Layer>5</Base_Layer>"
        "<Left_Justified>True</Left_Justified><No_Shell>True</No_Shell><Size>10 0</Size></CommandBarComponent>"
        "</CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "palette.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas = stage2_atlas();
    atlas.add({"i_sa_blank_button.tga", 0, 200, 40, 12, true});
    atlas.add({"i_sa_blank_button_over.tga", 48, 200, 40, 12, true});
    atlas.add({"i_special_border_button_mouseover.tga", 96, 200, 24, 25, true});
    atlas.add({"i_sa_seven.tga", 128, 200, 24, 25, true});
    atlas.add({"i_sa_twelve.tga", 160, 200, 24, 25, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    HudProviders providers;
    providers.abilities = [](const SelectedGroup& g, std::vector<HudAbility>& out) {
        if (g.ids != std::vector<uint32_t>{5}) return;  // unit 9 has none
        HudAbility a;
        a.ability_type = 7;
        a.icon = "i_sa_seven.tga";
        a.name_key = "TEXT_SEVEN";
        out.push_back(a);
        a.ability_type = 12;
        a.icon = "i_sa_twelve.tga";
        a.name_key = "TEXT_TWELVE_LONGER";
        a.targeted = true;
        a.recharge = 0.5f;
        out.push_back(a);
    };
    CommandBar bar(CommandBar::Mode::Tactical);
    bar.bind(t, atlas, fonts, nullptr);
    bar.resize(1024, 768);
    AbilityPalette palette;
    palette.bind(bar);
    const HudAbilityPalette request{5, {400, 300}};
    CHECK2(palette.draw(bar, request, providers, request.click_px, 1, 0) == 2);
    RoutedInput input;
    input.hud = {{HudPointerEvent::Kind::Click, Button::Left, bar.hit_test(470, 300), 470, 300}};
    HudAbilityButton selection;
    selection.ability.ability_type = 7;
    selection.users = {2, 5};
    std::vector<commands::EventData> events;
    palette.update(input, {&selection, 1}, false, events, nullptr);
    const uint32_t combined[] = {2, 5};
    CHECK2(events.size() == 1 && events.front() == ability_mode_event(combined, 7, true));
    bar.clear_frame();
    CHECK2(palette.draw(bar, request, providers, {591, 300}, 1, 0) == 0 && palette.closed());
    palette.update(input, {}, false, events, nullptr);
    CHECK2(events.size() == 1);

    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    fr.providers = providers;
    auto box_of = [&](int32_t id) -> const HudHitBox* {
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == id) return &h;
        return nullptr;
    };
    auto centre = [](const HudHitBox& h) { return Vec2f{0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y)}; };
    hud.build(fr, {}, {});  // closed
    CHECK2(hud.stats().palette_rows == 0 && !hud.palette_closed() && hud.hit_test(440, 300) < 0);
    fr.palette.unit = 5;
    fr.palette.click_px = {400.0f, 300.0f};
    fr.cursor_px = {400.0f, 300.0f};
    hud.build(fr, {}, {});
    CHECK2(hud.stats().palette_rows == 2 && !hud.palette_closed());
    const Vec2f click = hud.canvas().pixel_to_canvas(400.0f, 300.0f);
    HudTextStyle st;
    st.font = fonts.component_font("Arial", 8.0f, FontUse::Button, hud.canvas().font_height());
    const float name_w = measure_text_block(fonts, hud.canvas(), U"TEXT_TWELVE_LONGER", 0.0f, st).width;
    const auto icon0 = hud.hit_test(440, 300), label0 = hud.hit_test(470, 300), icon1 = hud.hit_test(440, 322);
    const HudHitBox *b0 = box_of(icon0), *t0 = box_of(label0), *b1 = box_of(icon1), *t1 = box_of(hud.hit_test(470, 322));
    CHECK2(b0 && t0 && b1 && t1);
    if (b0 && t0 && b1 && t1) {
        std::printf("ability palette: row 0 button (%.1f, %.1f), bar x %.1f..%.1f; row 1 button (%.1f, %.1f)\n", centre(*b0).x,
                    centre(*b0).y, t0->min.x, t0->max.x, centre(*b1).x, centre(*b1).y);
        CHECK2(near2(centre(*b0).x, click.x + 40.0f) && near2(centre(*b0).y, click.y));
        CHECK2(near2(centre(*b1).x, click.x + 40.0f) && near2(centre(*b1).y, click.y - 22.0f));
        CHECK2(near2(t0->min.x, click.x + 50.0f) && near2(t0->max.x - t0->min.x, name_w + 10.0f));
        CHECK2(near2(t1->min.x, t0->min.x) && near2(t1->max.x, t0->max.x) && near2(centre(*t1).y, click.y - 22.0f));
    }
    auto click_row = [&](int32_t id, Button b) {
        RoutedInput r;
        r.hover_component = id;
        r.hud = {{HudPointerEvent::Kind::Press, b, id, 0, 0}, {HudPointerEvent::Kind::Release, b, id, 0, 0},
                 {HudPointerEvent::Kind::Click, b, id, 0, 0}};
        std::pair<std::vector<commands::EventData>, std::vector<HudAction>> res;
        hud.update_input(r, false, false, 1.0, res.first, &res.second);
        return res;
    };
    const uint32_t users[1] = {5};
    {
        auto [cmds, acts] = click_row(label0, Button::Left);  // row 0's bar: ability 7 on
        CHECK2(cmds.size() == 1 && acts.empty() && cmds[0] == ability_mode_event(users, 7, true));
    }
    {
        auto [cmds, acts] = click_row(icon0, Button::Right);  // row 0's button, right: autofire
        CHECK2(cmds.size() == 1 && cmds[0] == ability_autofire_event(users, 7, true));
    }
    {
        auto [cmds, acts] = click_row(icon1, Button::Left);  // row 1: ability 12 is targeted
        CHECK2(cmds.empty() && acts.size() == 1 && acts[0].kind() == HudAction::Kind::BeginAbilityTargeting &&
               acts[0].as<hud_act::BeginAbilityTargeting>()->ability_type == 12 &&
               acts[0].as<hud_act::BeginAbilityTargeting>()->users == (std::vector<uint32_t>{5}));
    }
    fr.cursor_px = {400.0f + 40.0f + 149.0f, 300.0f};  // 149 units from row 0's button (1:1 at 1024 x 768): still open
    hud.build(fr, {}, {});
    CHECK2(hud.stats().palette_rows == 2 && !hud.palette_closed());
    fr.cursor_px = {400.0f + 40.0f + 151.0f, 300.0f};
    hud.build(fr, {}, {});
    CHECK2(hud.stats().palette_rows == 0 && hud.palette_closed() && !box_of(icon0));
    {
        auto [cmds, acts] = click_row(icon0, Button::Left);  // closed: a stale click does nothing
        CHECK2(cmds.empty() && acts.empty());
    }
    fr.cursor_px = fr.palette.click_px;
    fr.palette.unit = 9;  // no ability: closed
    hud.build(fr, {}, {});
    CHECK2(hud.stats().palette_rows == 0 && hud.palette_closed());
}

// #664 generic_flytext (0x305890 / 0x2ff5a0 [H]): solid for 30 frames, a 30-frame fade, gone after 60; rising 70 over its
// life; drawn at the projected point in the component's font.
void test_fly_texts() {
    const FlyTextLook a = fly_text_look(0), b = fly_text_look(30), c = fly_text_look(45), d = fly_text_look(60), e = fly_text_look(61);
    CHECK2(a.alive && a.alpha == 255 && a.rise == 0.0f);
    CHECK2(b.alive && b.alpha == 255 && near2(b.rise, 35.0f));
    CHECK2(c.alive && c.alpha == 127 && near2(c.rise, 52.5f));
    CHECK2(d.alive && d.alpha == 0 && near2(d.rise, 70.0f));
    CHECK2(!e.alive && !fly_text_look(-1).alive);
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"generic_flytext\"><Type>TextButton</Type>"
        "<Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>7</Font_Point_Size><Text_Emboss>True</Text_Emboss>"
        "<Text_Color>255 255 0 255</Text_Color><No_Shell>true</No_Shell><Base_Layer>1</Base_Layer>"
        "</CommandBarComponent></CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "fly.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    hud.build(fr, {}, {});
    CHECK2(hud.stats().fly_texts == 0);
    const std::vector<HudFlyText> texts = {{{512.0f, 300.0f}, c.rise, c.alpha, U"+18"}, {{100.0f, 100.0f}, 0.0f, 255, U"+5"}};
    fr.fly_texts = texts;
    hud.build(fr, {}, {});
    CHECK2(hud.stats().fly_texts == 2);
    // The first text's glyphs are yellow at half alpha, above (canvas +Y up) its projected point.
    const Vec2f at = hud.canvas().pixel_to_canvas(512.0f, 300.0f);
    bool found = false;
    for (uint32_t l = 0; l < kHudLayers && !found; ++l)
        for (const HudQuad& q : hud.draw_list().items(l, HudList::Text))
            if (q.color.r == 255 && q.color.g == 255 && q.color.b == 0 && q.color.a == 127 &&
                0.5f * (q.min.y + q.max.y) > at.y + 40.0f * hud.canvas().units_per_pixel_y)
                found = true;
    CHECK2(found);
}

// #478 skirmish_upgrade: the sidebar's slots drawn where 0x301190 puts them (right edge - 19, 309 down the column): a
// Tray = False slot with its icon only, a tray slot with its frame piece under the icon (icon at Size.y 0.8), and the
// in-progress text; no sidebar input, no slot.
void test_upgrade_sidebar_draw() {
    const std::string xml =
        "<CommandBarComponents><CommandBarComponent Name=\"skirmish_upgrade\"><Type>TextButton</Type>"
        "<Blank_Texture_Name>i_multi_slot_top.tga i_multi_slot_middle.tga i_multi_slot_bottom.tga i_multi_slot_whole.tga</Blank_Texture_Name>"
        "<Icon_Alternate_Texture_Name>i_interdictor_block.tga</Icon_Alternate_Texture_Name><Scale>1.0</Scale>"
        "<Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size><Text_Offset>0 -14</Text_Offset>"
        "<Base_Layer>2</Base_Layer><No_Shell>True</No_Shell><Offset>-19 309</Offset><Default_Offset>50 -38</Default_Offset>"
        "<Size>-5 0.8</Size></CommandBarComponent></CommandBarComponents>";
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "sidebar.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    TextureAtlas atlas = stage2_atlas();
    for (const char* n : {"i_multi_slot_top.tga", "i_multi_slot_middle.tga", "i_multi_slot_bottom.tga", "i_multi_slot_whole.tga"})
        atlas.add({n, 300, 0, 40, 40, true});
    atlas.add({"i_up_corrupt.tga", 300, 50, 30, 30, true});
    atlas.add({"i_up_shield.tga", 340, 50, 30, 30, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    hud.build(fr, {}, {});
    CHECK2(hud.stats().sidebar_slots == 0);
    SidebarInput in;
    in.completed = {5, 4};
    in.type = [](int32_t ty) {
        SidebarType o;
        o.tray = ty != 5;
        o.icon = ty == 5 ? "i_up_corrupt.tga" : "i_up_shield.tga";
        return o;
    };
    fr.sidebar = &in;
    hud.build(fr, {}, {});
    CHECK2(hud.stats().sidebar_slots == 2);
    const float x = 0.5f * hud.canvas().width - 19.0f;
    const auto quads_at = [&](float cx, float cy, std::vector<float>& widths) {
        widths.clear();
        for (uint32_t l = 0; l < kHudLayers; ++l)
            for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha))
                if (std::fabs(0.5f * (q.min.x + q.max.x) - cx) < 1.0f && std::fabs(0.5f * (q.min.y + q.max.y) - cy) < 1.0f)
                    widths.push_back(q.max.x - q.min.x);
    };
    std::vector<float> top, tray;
    quads_at(x, 309.0f, top);          // the corruption slot: its icon, no frame
    quads_at(x, 309.0f - 43.0f, tray);  // the tray slot after the gap: the whole frame and the icon
    CHECK2(top.size() == 1 && tray.size() == 2);
    if (top.size() == 1 && tray.size() == 2) {
        const float frame = std::max(tray[0], tray[1]), icon = std::min(tray[0], tray[1]);
        CHECK2(near2(icon / frame, 30.0f * 0.8f / 40.0f) && near2(top[0], icon));
    }
    fr.sidebar = nullptr;
    hud.build(fr, {}, {});
    CHECK2(hud.stats().sidebar_slots == 0);
}

// #1841: the options of a builder that is not a build pad take the unit portraits' places s_select_NN, as many as
// Tactical_Command_Bar_Buildable_Row_Count allows.
void test_build_option_row() {
    std::string xml = "<CommandBarComponents>";
    for (int i = 0; i < 26; ++i) {
        char name[16];
        std::snprintf(name, sizeof name, "s_select_%02d", i);
        xml += std::string("<CommandBarComponent Name=\"") + name + "\"><Type>TextButton</Type><Text_Offset2>0 -16</Text_Offset2>"
               "<Blank_Texture_Name>i_button_hologram.tga i_button_build.tga</Blank_Texture_Name><Font_Name>EmpireAtWar-Medium</Font_Name>"
               "<Tooltip_Text>QUEUE_FULL POP_CAP FUNDS</Tooltip_Text></CommandBarComponent>";
    }
    xml += "<CommandBarComponent Name=\"Build_00\"><Type>TextButton</Type></CommandBarComponent>"
           "<CommandBarComponent Name=\"special_button_00\"><Type>TextButton</Type></CommandBarComponent>"
           "<CommandBarComponent Name=\"sl_switch\"><Type>TextButton</Type><Hidden>True</Hidden></CommandBarComponent>"
           "</CommandBarComponents>";
    const data::XmlDocument doc = data::XmlDocument::parse(xml, "row.xml");
    ComponentTable t;
    CHECK2(doc.ok());
    t.parse(doc.root());
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    std::vector<HudUnit> units(2);
    units[0].id = 5;
    units[1].id = 6;
    for (HudUnit& u : units) u.selected = true;
    std::vector<HudTypeInfo> types(1);
    types[0].icon_name = "i_icon_unit.tga";
    std::vector<HudBuildOption> options(26);
    for (size_t i = 0; i < options.size(); ++i) {
        options[i].type_index = static_cast<uint16_t>(100 + i);
        options[i].cost = static_cast<int32_t>(10 * i);
    }
    options[0].icon = "i_icon_unit.tga";
    options[1].block = HudBuildOption::Block::Funds;
    TacticalHudFrame f;
    f.world.view = top_view2(1024, 768);
    f.faction_alt = 1;
    f.providers.abilities = [](const SelectedGroup&, std::vector<HudAbility>& out) { out.emplace_back().ability_type = 7; };
    types[0].ability_slots[0] = 7;
    const auto state = [&](const char* name) { return hud.buttons().find_state(static_cast<uint32_t>(t.find(name))); };
    const auto click = [&](const char* name) {
        const int32_t ci = t.find(name);
        Vec2f c{-1e9f, -1e9f};
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == ci) c = {0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y)};
        const Vec2f px = hud.canvas().canvas_to_pixel(c.x, c.y);
        const auto x = static_cast<int32_t>(px.x), y = static_cast<int32_t>(px.y);
        RoutedInput ri;
        ri.hover_component = hud.hit_test(x, y);
        ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, ri.hover_component, x, y},
                  {HudPointerEvent::Kind::Release, Button::Left, ri.hover_component, x, y},
                  {HudPointerEvent::Kind::Click, Button::Left, ri.hover_component, x, y}};
        std::vector<commands::EventData> cmds;
        std::vector<HudAction> acts;
        hud.update_input(ri, false, false, 1.0, cmds, &acts);
        return std::pair{std::move(cmds), std::move(acts)};
    };
    const auto bought = [&](const char* name) {
        const auto [cmds, acts] = click(name);
        const auto* buy = acts.size() == 1 ? acts[0].as<hud_act::TacticalBuy>() : nullptr;
        return cmds.empty() && buy && buy->builder == 777 ? static_cast<int32_t>(buy->type_index) : -1;
    };
    hud.build(f, units, types);
    CHECK2(hud.stats().panel_slots == 2 && hud.stats().build_options == 0 && hud.stats().ability_buttons == 1);
    CHECK2(state("s_select_00")->tooltip_index < 0);  // a portrait is not "queue full"

    // A builder selected with units: its options, no portraits.
    f.builder = 777;
    f.build_options = options;
    hud.build(f, units, types);
    CHECK2(hud.stats().panel_slots == 0 && hud.stats().build_options == 24 && hud.stats().ability_buttons == 0);
    // Retail (seen in a mod's instant action): the price is at the pad's lower middle, and the Empire has the first pad too.
    const auto has_quad = [&](HudList list, Vec2f at, const AtlasEntry* art) {
        for (uint32_t layer = 0; layer < 16; ++layer)
            for (const HudQuad& q : hud.draw_list().items(layer, list))
                if (near2(0.5f * (q.min.x + q.max.x), at.x, 8.0f) && near2(0.5f * (q.min.y + q.max.y), at.y, 2.0f) &&
                    (!art || near2(q.uv0.y * 256.0f, static_cast<float>(art->y), 1.0f)))
                    return true;
        return false;
    };
    const Vec2f slot = hud.layout().placement(static_cast<uint32_t>(t.find("s_select_00"))).center;
    CHECK2(has_quad(HudList::Alpha, slot, atlas.find("i_button_hologram.tga")) && !has_quad(HudList::Alpha, slot, atlas.find("i_button_build.tga")));
    f.builder = commands::kNoObject;  // a portrait stands in the pad's place (#2254)
    hud.build(f, units, types);
    CHECK2(hud.stats().panel_slots == 2 && has_quad(HudList::Alpha, slot, atlas.find("i_icon_unit.tga")) &&
           !has_quad(HudList::Alpha, slot, atlas.find("i_button_hologram.tga")) &&
           !has_quad(HudList::Alpha, slot, atlas.find("i_button_build.tga")));
    f.builder = 777;
    hud.build(f, units, types);
    CHECK2(has_quad(HudList::Text, {slot.x, slot.y - 16.0f}, nullptr) && !has_quad(HudList::Text, {slot.x, slot.y + 16.0f}, nullptr));
    CHECK2(bought("s_select_00") == 100 && bought("s_select_23") == 123 && click("s_select_24").second.empty());
    CHECK2(state("s_select_00")->text2 == U"0" && state("s_select_00")->tooltip_index < 0);  // its text is the pop-up's
    CHECK2(state("s_select_01")->disabled && state("s_select_01")->tooltip_index == 2);
    const auto subject = hud.build_subject(t.find("s_select_01"));
    CHECK2(subject && subject->type_index == 101 && subject->cost == 10 && subject->row && !hud.build_subject(t.find("Build_00")));
    // The icon keeps its picture's own size, and the cursor over an option changes nothing.
    const auto pad_quads = [&] {
        std::vector<HudQuad> out;
        for (uint32_t layer = 0; layer < kHudLayers; ++layer)
            for (const HudList list : {HudList::Alpha, HudList::Additive})
                for (const HudQuad& q : hud.draw_list().items(layer, list))
                    if (near2(0.5f * (q.min.x + q.max.x), slot.x, 2.0f) && near2(0.5f * (q.min.y + q.max.y), slot.y, 2.0f)) out.push_back(q);
        return out;
    };
    const std::vector<HudQuad> still = pad_quads();
    CHECK2(still.size() == 2 && near2(still[1].max.x - still[1].min.x, 30.0f));
    RoutedInput over;
    over.hover_component = t.find("s_select_00");
    std::vector<commands::EventData> none;
    hud.update_input(over, false, false, 1.0, none);
    hud.build(f, units, types);
    CHECK2(hud.buttons().visual(static_cast<uint32_t>(over.hover_component)) == ButtonVisual::MouseOver && pad_quads().size() == 2);
    CHECK2(click("s_select_01").second.empty() && !state("Build_00")->text2.size());

    // The first two places stay free for the weapon switch, in land and in space.
    f.bombard.shown = true;
    hud.build(f, units, types);
    CHECK2(hud.stats().build_options == 22 && bought("s_select_02") == 100 && click("s_select_00").second.empty());
    f.bombard.shown = false;
    hud.buttons().state(static_cast<uint32_t>(t.find("sl_switch"))).hidden = false;
    hud.build(f, units, types);
    CHECK2(hud.stats().build_options == 22 && bought("s_select_02") == 100);
    hud.buttons().state(static_cast<uint32_t>(t.find("sl_switch"))).hidden = true;

    // A build pad's options are its ring, beside the portraits.
    f.has_build_anchor = true;
    f.build_anchor_px = {512.0f, 384.0f};
    hud.build(f, units, types);
    CHECK2(hud.stats().panel_slots == 2 && hud.stats().build_options == 1 && bought("Build_00") == 100);

    // The builder gone: the places are portraits again, live and without the options' texts.
    f.has_build_anchor = false;
    options.assign(2, options[1]);  // both blocked
    f.build_options = options;
    hud.build(f, units, types);
    CHECK2(state("s_select_00")->disabled);
    f.builder = commands::kNoObject;
    f.build_options = {};
    hud.build(f, units, types);
    CHECK2(hud.stats().panel_slots == 2 && !state("s_select_00")->disabled && !hud.build_subject(t.find("s_select_00")));
    const auto [cmds, acts] = click("s_select_00");
    CHECK2(acts.empty() && cmds.size() == 1 && cmds[0].type() == commands::EventType::Select);
}

// Drag-select box (Playtest 3): drawn from the drag threshold on, over exactly the bounds box_select uses on release.
void test_drag_box() {
    ComponentTable t;
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view("<CommandBarComponents></CommandBarComponents>"), "e.xml");
    CHECK2(doc.ok());
    t.parse(doc.root());
    const TextureAtlas atlas = stage2_atlas();
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1024, 768);
    TacticalHudFrame fr;
    fr.world.view = top_view2(1024, 768);
    const uint8_t lb = button_bit(Button::Left);
    InputState in;
    InputFrame f;
    f.width = 1024;
    f.height = 768;
    f.dt = 1.0f / 30.0f;
    auto step = [&](int32_t x, int32_t y, uint8_t down, uint8_t pressed, uint8_t released) {
        f.time += f.dt;
        f.mouse_x = x;
        f.mouse_y = y;
        f.buttons_down = down;
        f.buttons_pressed = pressed;
        f.buttons_released = released;
        in.update(f);
        fr.drag_select = in.button(Button::Left).dragging;  // the host's feed (game_main tactical HUD frame)
        fr.drag_rect = in.button(Button::Left).drag;
        hud.build(fr, {}, {});
    };
    auto drag_quads = [&] { return hud.draw_list().items(kDragBoxLayer, HudList::Alpha); };
    // Press, then 3 px (3.6 px from the press): below the 4 px threshold -> no box, a release here would be a click.
    step(200, 150, lb, lb, 0);
    CHECK2(!hud.stats().drag_box && drag_quads().empty());
    step(203, 152, lb, 0, 0);
    CHECK2(!in.button(Button::Left).dragging && !hud.stats().drag_box && drag_quads().empty());
    // Past the threshold: the box, press pixel -> cursor pixel inclusive (drag_select_bounds), resizing with the cursor.
    step(204, 153, lb, 0, 0);
    CHECK2(in.button(Button::Left).dragging && hud.stats().drag_box);
    step(520, 400, lb, 0, 0);
    CHECK2(hud.stats().drag_box);
    const PixelBounds pb = drag_select_bounds(in.button(Button::Left).drag);
    CHECK2(pb.x0 == 200.0f && pb.y0 == 150.0f && pb.x1 == 521.0f && pb.y1 == 401.0f);
    const auto q = drag_quads();
    CHECK2(q.size() == 5);
    if (q.size() == 5) {
        const HudCanvas& c = hud.canvas();
        float lo_x = 1e9f, lo_y = 1e9f, hi_x = -1e9f, hi_y = -1e9f;
        for (const HudQuad& e : q) {
            const Vec2f a = c.canvas_to_pixel(e.min.x, e.max.y), b = c.canvas_to_pixel(e.max.x, e.min.y);  // top-left, bottom-right
            lo_x = std::min(lo_x, a.x);
            lo_y = std::min(lo_y, a.y);
            hi_x = std::max(hi_x, b.x);
            hi_y = std::max(hi_y, b.y);
            CHECK2(e.page == kHudPageWhite);
        }
        CHECK2(near2(lo_x, pb.x0, 0.01f) && near2(lo_y, pb.y0, 0.01f) && near2(hi_x, pb.x1, 0.01f) && near2(hi_y, pb.y1, 0.01f));
        // Fill first (inset by the 1-pixel outline), then the four outline edges.
        CHECK2(q[0].color == kDragBoxFill);
        const Vec2f fa = c.canvas_to_pixel(q[0].min.x, q[0].max.y), fb = c.canvas_to_pixel(q[0].max.x, q[0].min.y);
        CHECK2(near2(fa.x, pb.x0 + 1, 0.01f) && near2(fa.y, pb.y0 + 1, 0.01f) && near2(fb.x, pb.x1 - 1, 0.01f) &&
               near2(fb.y, pb.y1 - 1, 0.01f));
        for (size_t i = 1; i < 5; ++i) CHECK2(q[i].color == kDragBoxOutline);
    }
    {  // #734 (0x02ee40): Neutral_UI_Color outline, the fill at alpha 0.2 + flicker (<= 0.12)
        // ledger: verifies GameConstants.Neutral_UI_Color
        // ledger: verifies GameConstants.Use_Neutral_UI_Color
        const HudConstants h0{};
        CHECK2(h0.use_neutral_ui_color && h0.neutral_ui_color == (Rgba8{150, 150, 150, 255}));
        const DragBoxColors d0 = drag_box_colors(h0.neutral_ui_color, 0.0f);
        CHECK2(d0.outline == kDragBoxOutline && d0.fill == kDragBoxFill && kDragBoxFill.a == 51);
        CHECK2(drag_box_colors(h0.neutral_ui_color, 0.12f).fill.a == 82 && drag_box_colors(h0.neutral_ui_color, 5.0f).fill.a == 82);
        const data::XmlDocument nd = data::XmlDocument::parse(std::string_view(
            "<GameConstants><Use_Neutral_UI_Color>False</Use_Neutral_UI_Color>"
            "<Neutral_UI_Color>10, 20, 30, 200</Neutral_UI_Color></GameConstants>"));
        const HudConstants hn = hud_constants_from(nd.root());
        CHECK2(!hn.use_neutral_ui_color && hn.neutral_ui_color == (Rgba8{10, 20, 30, 200}));
        HudDrawList cl;
        const DragBoxColors dc = drag_box_colors(hn.neutral_ui_color, 0.0f);
        CHECK2(add_drag_box(cl, hud.canvas(), DragRect{10, 10, 60, 40}, kDragBoxLayer, dc) == 5);
        const auto cq = cl.items(kDragBoxLayer, HudList::Alpha);
        CHECK2(cq.size() == 5 && cq[0].color == (Rgba8{10, 20, 30, 51}) && cq[1].color == hn.neutral_ui_color);
    }
    {  // #734 CB_Movie_Color (0x2fc7a0): FoC 255 255 255 220 (space separated); the advisor quad takes it
        // ledger: verifies GameConstants.CB_Movie_Color
        CHECK2(HudConstants{}.cb_movie_color == (Rgba8{255, 255, 255, 220}));
        const data::XmlDocument md = data::XmlDocument::parse(std::string_view(
            "<GameConstants><CB_Movie_Color>255 128 64 200</CB_Movie_Color></GameConstants>"));
        const Rgba8 mc = hud_constants_from(md.root()).cb_movie_color;
        CHECK2(mc == (Rgba8{255, 128, 64, 200}));
        HudDrawList ml;
        add_movie_quad(ml, 0, {0, 0}, {10, 10}, 20, true, mc);
        CHECK2(ml.items(0, HudList::Alpha).size() == 1 && ml.items(0, HudList::Alpha)[0].color == mc);
    }
    // The release selects what the drawn box covers: a unit projected in the box's last pixel column is in, one pixel
    // further right is out (box_select over the same DragRect).
    tactical::TreeSet trees(1);
    const View& v = fr.world.view;
    auto put = [&](uint32_t id, float px, float py) {
        Vec3 g;
        CHECK2(ray_plane_z(screen_ray(v, px, py), 0.0f, g));
        trees.add(id, {{g.x - 0.01f, g.y - 0.01f, -0.01f}, {g.x + 0.01f, g.y + 0.01f, 0.01f}}, 1, {0});
    };
    put(1, 520.5f, 300.5f);  // last column inside
    put(2, 521.5f, 300.5f);  // first column outside
    put(3, 200.5f, 150.5f);  // the press pixel
    put(4, 360.0f, 149.5f);  // above the top row
    step(520, 400, 0, 0, lb);
    CHECK2(in.button(Button::Left).drag_ended && !hud.stats().drag_box && drag_quads().empty());  // gone on release
    tactical::QueryContext qc;
    const std::vector<uint32_t> sel = box_select(trees.player(0), v, in.button(Button::Left).drag, tactical::kSkipDead, qc);
    CHECK2((sel == std::vector<uint32_t>{1, 3}));
    // A single-pixel-wide drag (vertical line): no fill, top + bottom + left only, still inside the bounds.
    HudDrawList thin;
    CHECK2(add_drag_box(thin, hud.canvas(), DragRect{10, 10, 10, 40}) == 3);
}

// ------------------------------------------------------------------------------------------- tactical HUD stage 2
// #1603: r_close is authored below all five rows. The one-row tray in TR
// has its button four 46-unit rows higher, including the clickable area.
void test_reinforcement_tray() {
    const auto doc = data::XmlDocument::parse(R"(<CommandBarComponents>
        <CommandBarComponent Name="i_main_reinforce"><Type>Shell</Type></CommandBarComponent>
        <CommandBarComponent Name="r_close"><Type>TextButton</Type><Icon_Texture_Name>close.tga</Icon_Texture_Name></CommandBarComponent>
        <CommandBarComponent Name="r_0000"><Type>TextButton</Type><Base_Layer>6</Base_Layer>
            <Drag_And_Drop>True</Drag_And_Drop>
            <Disabled_Darken>True</Disabled_Darken>
            <Mouse_Over_Texture_Name>frame.tga</Mouse_Over_Texture_Name>
            <Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size>
            <Text_Offset>14 -17</Text_Offset></CommandBarComponent>
        <CommandBarComponent Name="r_0001"><Type>TextButton</Type><Drag_And_Drop>False</Drag_And_Drop></CommandBarComponent>
        </CommandBarComponents>)", "reinforce.xml");
    ComponentTable table;
    table.parse(doc.root());
    TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 256;
    atlas.add({"close.tga", 0, 0, 128, 20, true});
    atlas.add({"ship.tga", 0, 20, 46, 46, true});
    atlas.add({"frame.tga", 50, 20, 46, 46, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(table, atlas, fonts);
    ShellBone close;
    close.name = "r_close";
    close.x = 96.0f;
    close.y = -270.0f;
    close.half_size = {64.0f, 10.0f};
    ShellBone pad;
    pad.name = "r_0000";
    pad.x = 32.0f;
    pad.y = -49.0f;
    pad.half_size = {23.0f, 23.0f};
    pad.rect_center = {1.0f, 1.0f};
    ShellBone fixed = pad;
    fixed.name = "r_0001";
    fixed.x += 46.0f;
    hud.layout().set_shell_bones(static_cast<uint32_t>(table.find("i_main_reinforce")), {close, pad, fixed});
    hud.resize(1024, 768);
    TacticalHudFrame frame;
    frame.world.view = top_view2(1024, 768);
    frame.command_buttons.present = true;
    const int32_t ci = table.find("r_close");
    const HudWing wing{U"FIGHTERS", U"F2", 1, {123}, false};
    frame.wings = {&wing, 1};
    hud.build(frame, {}, {});
    CHECK2(hud.stats().wings == 1);
    CHECK2(hud.toggle_reinforce_list(true) == TacticalHud::ReinforceListToggle::Opened);
    for (const auto [count, y] : {std::pair{1u, 186}, {4u, 186}, {5u, 232}, {9u, 278}, {13u, 324}, {20u, 370}, {0u, 186}}) {
        frame.providers.reinforcements = [count](std::vector<HudReinforcement>& out) { out.resize(count); };
        hud.build(frame, {}, {});
        CHECK2(hud.hit_test(96, y) == ci);
        CHECK2(hud.stats().wings == 0);
        CHECK2(hud.hit_test(96, y == 370 ? 186 : 370) != ci);
        const auto& p = hud.layout().placement(static_cast<uint32_t>(ci));
        CHECK2(near2(p.center.y, 384.0f - static_cast<float>(y)) && near2(p.rect_center.y, p.center.y));
    }
    const int32_t slot = table.find("r_0000");
    frame.providers.reinforcements = [](std::vector<HudReinforcement>& out) {
        auto& r = out.emplace_back();
        r.unit = 555;
        r.icon = "ship.tga";
        r.count = 2;
    };
    hud.build(frame, {}, {});
    RoutedInput hover;
    hover.hover_component = slot;
    std::vector<commands::EventData> cmds;
    hud.update_input(hover, false, false, 0.5, cmds);
    hud.build(frame, {}, {});
    // TR's black-backed hover corners are marked as alpha, even for a same-sized portrait.
    CHECK2(hud.draggable_reinforcement(slot) && hud.draggable_reinforcement(slot)->unit == 555);
    CHECK2(!hud.draggable_reinforcement(ci));
    const auto portrait = hud.draw_list().items(6, HudList::Alpha);
    const auto corners = hud.draw_list().items(6, HudList::Additive);
    CHECK2(portrait.size() == 1 && near2(portrait[0].uv0.x, 0.0f));
    CHECK2(corners.size() == 1 && near2(corners[0].uv0.x, 50.0f / 256.0f));
    const auto caption = hud.draw_list().items(6, HudList::Text);
    CHECK2(!caption.empty());
    const Vec2f at = hud.layout().placement(static_cast<uint32_t>(slot)).rect_center;
    for (const HudQuad& q : caption) {
        CHECK2(q.min.x > at.x && q.max.y < at.y);  // lower right of the pad
    }
    // Cargo stays at full brightness but has no space reinforcement command.
    frame.providers.reinforcements = [](std::vector<HudReinforcement>& out) {
        auto& cargo = out.emplace_back();
        cargo.icon = "ship.tga";
        cargo.available = false;
    };
    hud.build(frame, {}, {});
    const auto cargo = hud.draw_list().items(6, HudList::Alpha);
    CHECK2(cargo.size() == 1 && cargo[0].color.r == 255 && !hud.draggable_reinforcement(slot));
    frame.providers.reinforcements = [](std::vector<HudReinforcement>& out) {
        out.emplace_back().unit = 555;
        out.emplace_back().unit = 556;
    };
    hud.build(frame, {}, {});
    CHECK2(hud.draggable_reinforcement(slot) && !hud.draggable_reinforcement(table.find("r_0001")));
    frame.world.interface_hidden = true;
    hud.build(frame, {}, {});
    CHECK2(!hud.draggable_reinforcement(slot));
    frame.world.interface_hidden = false;
    frame.providers.reinforcements = [](std::vector<HudReinforcement>& out) { out.emplace_back().available = false; };
    hud.build(frame, {}, {});
    CHECK2(!hud.draggable_reinforcement(slot));
    frame.providers.reinforcements = {};
    hud.build(frame, {}, {});
    CHECK2(!hud.draggable_reinforcement(slot));
    CHECK2(hud.draw_list().items(6, HudList::Text).empty());
    RoutedInput ri;
    ri.hud = {{HudPointerEvent::Kind::Click, Button::Left, hud.hit_test(96, 186), 96, 186}};
    hud.update_input(ri, false, false, 1.0, cmds);
    CHECK2(!hud.reinforce_list_open() && cmds.empty());
    hud.build(frame, {}, {});
    CHECK2(hud.hit_test(96, 186) != ci);
}

void test_tactical_stage2() {
    const ComponentTable t = stage2_table();
    TextureAtlas atlas = stage2_atlas();
    atlas.add({"i_radar_focus.tga", 0, 220, 30, 30, true});
    auto box = make_box_rasterizer();
    FontCache fonts(*box);
    TacticalHud hud;
    hud.init(t, atlas, fonts);
    hud.resize(1280, 720);
    std::vector<HudTypeInfo> types(2);
    types[0].ability_slots[0] = types[1].ability_slots[0] = 7;
    types[1].ability_slots[1] = 12;
    std::vector<HudUnit> units(3);
    for (uint32_t i = 0; i < 3; ++i) {
        units[i].id = 20 + i;
        units[i].type = i == 2 ? 1u : 0u;
        units[i].owner = 0;
        units[i].selected = true;
        units[i].position = {static_cast<float>(i) * 100.0f - 100.0f, 50.0f, 0};
    }
    TacticalHudFrame fr;
    fr.world.view = top_view2(1280, 720);
    fr.map_min_x = fr.map_min_y = -1000;
    fr.map_max_x = fr.map_max_y = 1000;
    fr.time = 1.0;
    fr.providers.abilities = [](const SelectedGroup& g, std::vector<HudAbility>& out) {
        HudAbility a;
        a.ability_type = 7;  // shared by both groups
        a.icon = "i_icon_unit.tga";
        a.recharge = g.type == 0 ? 0.25f : 0.5f;
        out.push_back(a);
        if (g.type == 1) {
            HudAbility b;
            b.ability_type = 12;
            b.targeted = true;
            b.icon = "i_icon_unit.tga";
            out.push_back(b);
        }
    };
    fr.providers.build_queue = [](std::vector<HudQueueEntry>& out) {
        // Two builders' units, then an upgrade: each queue has its own places, `index` counts the builder's orders.
        out.push_back({.type_index = 31, .progress = 0.4f, .location = 901});
        out.push_back({.type_index = 32, .progress = 0.9f, .location = 900, .cost = 60});
        out.push_back({.type_index = 33, .progress = 0.1f, .location = 900, .queue = 1, .index = 1});
    };
    fr.providers.reinforcements = [](std::vector<HudReinforcement>& out) {
        HudReinforcement r;
        r.unit = 555;
        r.icon = "i_icon_unit.tga";
        out.push_back(r);
    };
    RadarEvents pings;
    RadarSettings rs;
    pings.add(rs, "Default_Click", 0, 0);
    fr.radar_events = &pings;
    CHECK2(hud.toggle_reinforce_list(true) == TacticalHud::ReinforceListToggle::Opened);  // #463: the list shown
    hud.build(fr, units, types);
    const TacticalHudStats& st = hud.stats();
    CHECK2(st.panel_slots == 2 && st.ability_buttons == 2 && st.queue_entries == 3 && st.reinforcements == 1 && st.radar_events == 1);
    {  // 0x31a940: units from tqueue05, upgrades from tqueue00. The head of each has the dial and the percentage, under the icon.
        const auto queue_state = [&](const char* name) { return hud.buttons().find_state(static_cast<uint32_t>(t.find(name))); };
        const ButtonRuntime *units0 = queue_state("tqueue05"), *units1 = queue_state("tqueue06"), *upgrade = queue_state("tqueue00");
        CHECK2(units0 && units0->text == U"40%" && near2(units0->build_fill, 40.0f));
        CHECK2(units1 && units1->text.empty() && units1->build_fill == 100.0f);  // it waits: no dial over it
        CHECK2(upgrade && upgrade->text == U"10%");
        const Rgba8 red = HudConstants{}.right_queue_tint;  // red and see-through, both queues
        CHECK2(units0->tint == red && units1->tint == red && upgrade->tint == red);
        const Vec2f at = hud.layout().placement(static_cast<uint32_t>(t.find("tqueue05"))).center;
        float text_y = 1.0e9f;
        for (uint32_t layer = 0; layer < kHudLayers; ++layer)
            for (const HudQuad& quad : hud.draw_list().items(layer, HudList::Text))
                if (std::fabs(quad.min.x - at.x) < 15.0f && std::fabs(quad.min.y - at.y) < 40.0f) text_y = 0.5f * (quad.min.y + quad.max.y);
        CHECK2(near2(text_y, at.y - 20.0f, 3.0f));
        const auto subject = hud.build_subject(t.find("tqueue06"));
        CHECK2(subject && subject->type_index == 32 && subject->cost == 60 && !subject->row);
        ButtonRuntime building;
        show_queue_progress(building, {.progress = 0.189f}, true);
        CHECK2(building.text == U"18%" && near2(building.build_fill, 18.9f));
        show_queue_progress(building, {.progress = 0.189f}, false);
        CHECK2(building.text.empty() && building.build_fill == 100.0f);
    }
    CHECK2(st.buttons >= 2);  // b_retreat, b_option_t (b_hidden_t stays hidden)
    CHECK2(st.radar_blips == 3 && st.radar_icons == 0 && hud.radar_models().empty());  // no settings: the ring stand-in
    {  // Radar_Icon_Name per type, Is_Visible_On_Enemy_Radar, radar event models (legacy docs/re/UI.md §1.7)
        std::vector<HudTypeInfo> rt = types;
        rt[1].radar_icon = "i_icon_unit.tga";
        rt[1].radar_icon_size = {0.1f, 0.1f};
        rt[0].visible_on_enemy_radar = false;
        std::vector<HudUnit> ru = units;
        ru[0].owner = 1;  // hostile, type 0: hidden on the radar
        const data::XmlDocument rd = data::XmlDocument::parse(std::string_view(
            R"(<RadarMap><RadarMapEvents><Radar_Map_Event name="Default_Click"><Event_Model_Name>I_minimap_default_click.alo</Event_Model_Name>
               <Event_Model_Scale>0.002</Event_Model_Scale><Event_Duration>.8</Event_Duration></Radar_Map_Event></RadarMapEvents></RadarMap>)"));
        RadarSettings rs2;
        CHECK2(rs2.parse(rd.root()));
        TacticalHudFrame f2 = fr;
        f2.radar_settings = &rs2;
        f2.radar_event_models = true;
        hud.build(f2, ru, rt);
        const TacticalHudStats& s2 = hud.stats();
        CHECK2(s2.radar_blips == 2 && s2.radar_icons == 1 && s2.radar_models == 1 && s2.radar_events == 1);
        const auto& models = hud.radar_models();
        CHECK2(models.size() == 1 && models[0].model == "I_minimap_default_click.alo" &&
               near2(models[0].scale, 0.002f * 0.5f * hud.canvas().width) && near2(models[0].center.x, hud.radar_view().center.x));
        {  // #1817: a hidden screen HUD takes the ping models with it (the host draws them after the HUD)
            TacticalHudFrame gone = f2;
            gone.world.overview = true;
            hud.build(gone, ru, rt);
            CHECK2(hud.screen_hidden() && hud.radar_models().empty());
            hud.build(f2, ru, rt);
            CHECK2(!hud.screen_hidden() && hud.radar_models().size() == 1);
        }
        {  // #1238 (0x35b4d0 [H]): Radar_Range_Icon_Name, the range disc over an icon blip
            // ledger: verifies GameObjectType.Radar_Range_Icon_Name
            std::vector<HudTypeInfo> gt = rt;
            gt[1].radar_range_icon = "i_icon_unit.tga";
            gt[1].reinforce_range = 250.0f;  // an own REINFORCEMENT_POINT while the reinforcement list shows
            hud.build(f2, ru, gt);
            CHECK2(hud.stats().radar_ranges == 1);
            const float want = 500.0f * hud.radar_view().size.x / (f2.map_max_x - f2.map_min_x);
            bool ranged = false;  // 2 x radius world units across, alpha 100
            for (uint32_t l = 0; l < kHudLayers; ++l)
                for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha))
                    ranged = ranged || (near2(q.max.x - q.min.x, want, 0.01f) && q.color.a == 100);
            CHECK2(ranged);
            HudTypeInfo sht;
            sht.radar_model_blip = true;  // SPACE_OBSTACLE: the model-box blip gets a range too
            sht.base_shield_range = 740.0f;
            HudUnit su;
            su.shield_on = true;
            CHECK2(radar_range_radius(su, sht, true, true) == 0.0f);  // a shield without a range icon: nothing, no fallback
            sht.radar_range_icon = "i_radar_shield.tga";
            CHECK2(radar_range_radius(su, sht, false, false) == 740.0f);  // enemies see a shield's range too
            su.shield_on = false;
            CHECK2(radar_range_radius(su, sht, true, true) == 0.0f);
            sht.reinforce_range = 250.0f;
            CHECK2(radar_range_radius(su, sht, true, true) == 250.0f);
            CHECK2(radar_range_radius(su, sht, false, true) == 0.0f && radar_range_radius(su, sht, true, false) == 0.0f);
            sht.radar_model_blip = false;  // a dot-only blip: no range
            CHECK2(radar_range_radius(su, sht, true, true) == 0.0f);
            hud.build(f2, ru, rt);
        }
        bool icon_sized = false;  // the icon quad: 0.1 x radar size (0x26ba90: a half-extent in -1..1 space)
        for (uint32_t l = 0; l < kHudLayers; ++l)
            for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha))
                icon_sized = icon_sized || near2(q.max.x - q.min.x, 0.1f * hud.radar_view().size.x, 0.01f);
        CHECK2(icon_sized);
        {  // mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md): Radar_Icon_Scale_Land / Radar_Icon_Scale_Space multiply the icon
           // size in that mode.
            // ledger: verifies GameObjectType.Radar_Icon_Scale_Land
            // ledger: verifies GameObjectType.Radar_Icon_Scale_Space
            std::vector<HudTypeInfo> scaled_types = rt;
            scaled_types[1].radar_scale_space = 2.0f;
            scaled_types[1].radar_scale_land = 3.0f;
            for (const bool land : {false, true}) {
                TacticalHudFrame f3 = f2;
                f3.world.land = land;
                hud.build(f3, ru, scaled_types);
                bool scaled = false;  // 0.1 x radar size x the mode's scale
                const float want = 0.1f * hud.radar_view().size.x * (land ? 3.0f : 2.0f);
                for (uint32_t l = 0; l < kHudLayers; ++l)
                    for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha)) scaled = scaled || near2(q.max.x - q.min.x, want, 0.01f);
                CHECK2(scaled);
            }
            hud.build(f2, ru, rt);
        }
        {  // mcx4 t14 (legacy docs/re/MCX4_PRES_RE_ANSWERS_3.md Q12): the turned quad and the Radar_Rotate_Icon UV shift
            // ledger: verifies GameObjectType.Radar_Rotate_Icon
            const TextureAtlas no_atlas;
            HudDrawList td;
            // a 4 x 2 white quad at (10, 10) turned 90 degrees counter-clockwise: top-left (8, 11) -> (9, 8)
            CHECK2(add_atlas_quad_turned(td, 0, HudList::Alpha, no_atlas, "none", {10, 10}, {}, 1.0f, Rgba8{}, 1.5707963f, false, {4, 2}));
            CHECK2(add_atlas_quad_turned(td, 0, HudList::Alpha, no_atlas, "none", {10, 10}, {}, 1.0f, Rgba8{}, 0.0f, true, {4, 2}));
            const auto tq = td.items(0, HudList::Alpha);
            CHECK2(tq.size() == 2 && tq[0].has_corners && near2(tq[0].corners[0].x, 9.0f) && near2(tq[0].corners[0].y, 8.0f));
            // Radar_Rotate_Icon alone: the texture's top-left corner sits at the quad's top-right (12, 11)
            CHECK2(tq.size() == 2 && near2(tq[1].corners[0].x, 12.0f) && near2(tq[1].corners[0].y, 11.0f) &&
                   near2(tq[1].corners[3].x, 8.0f) && near2(tq[1].corners[3].y, 11.0f));
        }
        {  // Radar_Register_As_Foreground_Object puts the blip one layer above the rest
            // ledger: verifies GameObjectType.Radar_Register_As_Foreground_Object
            std::vector<HudTypeInfo> fg_types = rt;
            fg_types[1].radar_foreground = true;
            std::vector<size_t> base_n(kHudLayers), fg_n(kHudLayers);
            hud.build(f2, ru, rt);
            for (uint32_t l = 0; l < kHudLayers; ++l) base_n[l] = hud.draw_list().items(l, HudList::Alpha).size();
            hud.build(f2, ru, fg_types);
            for (uint32_t l = 0; l < kHudLayers; ++l) fg_n[l] = hud.draw_list().items(l, HudList::Alpha).size();
            bool moved_up = false;  // one quad left layer l - 1 for layer l
            for (uint32_t l = 1; l < kHudLayers; ++l) moved_up = moved_up || (fg_n[l] == base_n[l] + 1 && fg_n[l - 1] + 1 == base_n[l - 1]);
            CHECK2(moved_up);
            hud.build(f2, ru, rt);
        }
        {  // #726 Radar_Clip_To_Visible_Region: an off-map blip is clamped 400 units inside the region instead of dropped
            // ledger: verifies GameObjectType.Radar_Clip_To_Visible_Region
            const Vec2f in = radar_clip_position({5000.0f, -9000.0f}, -1000.0f, -2000.0f, 1000.0f, 2000.0f);
            CHECK2(near2(in.x, 600.0f) && near2(in.y, -1600.0f));
            const Vec2f mid = radar_clip_position({10.0f, 20.0f}, -1000.0f, -2000.0f, 1000.0f, 2000.0f);
            CHECK2(near2(mid.x, 10.0f) && near2(mid.y, 20.0f));
            std::vector<HudUnit> cu = units;
            cu[0].position.x = fr.map_max_x + 5000.0f;  // off the map
            hud.build(fr, cu, types);
            const uint32_t dropped = hud.stats().radar_blips;
            std::vector<HudTypeInfo> ct = types;
            for (HudTypeInfo& ti : ct) ti.radar_clip = true;
            hud.build(fr, cu, ct);
            CHECK2(hud.stats().radar_blips == dropped + 1);
            hud.build(fr, units, types);
        }
        {  // R5 sensor jamming (ABILITY_VISUALS 3): hostile jammed units drop off the radar; own / allied jammed ones stay
            std::vector<HudUnit> ju = units;
            ju[0].owner = 1;
            ju[0].jammed = true;   // hostile + jammed: no blip
            ju[1].jammed = true;   // own + jammed: still shown
            ju[2].owner = 1;       // hostile, not jammed: shown
            hud.build(fr, ju, types);
            CHECK2(hud.stats().radar_blips == 2);
            ju[0].jammed = false;
            hud.build(fr, ju, types);
            CHECK2(hud.stats().radar_blips == 3);
            // R5 stealth (ABILITY_VISUALS 1.4, same filter 0x35b4d0): hostile stealthed units drop off the radar, own ones stay
            ju[0].stealthed = true;  // hostile + stealthed: no blip
            ju[1].stealthed = true;  // own + stealthed: still shown
            hud.build(fr, ju, types);
            CHECK2(hud.stats().radar_blips == 2);
            ju[0].stealthed = false;
            hud.build(fr, ju, types);
            CHECK2(hud.stats().radar_blips == 3);
        }
        {  // #320: a story blip draws the radar_blip art (i_radar_focus.tga, 30 x 30) at alpha = pulse, scale pulse / 512 + 0.5
            RadarEvents blips;
            const RadarView& rvw = hud.radar_view();
            blips.set_marker("objective_blip", 0.5f * (rvw.min_x + rvw.max_x), 0.5f * (rvw.min_y + rvw.max_y));
            TacticalHudFrame f3 = f2;
            f3.radar_events = &blips;
            auto blip_width = [&](uint8_t alpha) {
                float wdt = -1.0f;
                for (uint32_t l = 0; l < kHudLayers; ++l)
                    for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha))
                        if (q.color == Rgba8{255, 255, 255, alpha} && !q.has_corners) wdt = q.max.x - q.min.x;  // #1069: not a camera-frame line
                return wdt;
            };
            hud.build(f3, ru, rt);
            const TacticalHudStats& s3 = hud.stats();
            CHECK2(s3.radar_events == 1 && s3.radar_models == 0 && hud.radar_models().empty());
            CHECK2(near2(blip_width(255), 30.0f * (255.0f / 512.0f + 0.5f)));
            blips.update(0.125f);  // 255 - 128: alpha 127, smaller
            hud.build(f3, ru, rt);
            CHECK2(near2(blip_width(127), 30.0f * (127.0f / 512.0f + 0.5f)));
        }
        hud.build(fr, units, types);  // back to the plain frame
    }
    // The shared ability merges both groups' users and the best recharge.
    auto center_px = [&](const char* name) {
        const int32_t id = t.find(name);
        Vec2f c = hud.layout().placement(static_cast<uint32_t>(id)).center;
        for (const HudHitBox& h : hud.hit_boxes())  // a pair of ability buttons stands left of its places (#2282)
            if (h.component == id) c = {0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y)};
        const Vec2f px = hud.canvas().canvas_to_pixel(c.x, c.y);
        return std::pair<int32_t, int32_t>{static_cast<int32_t>(px.x), static_cast<int32_t>(px.y)};
    };
    auto click = [&](const char* name, Button b, bool shift = false) {
        const auto [x, y] = center_px(name);
        const int32_t comp = hud.hit_test(x, y);
        RoutedInput ri;
        ri.hover_component = comp;
        ri.hud = {{HudPointerEvent::Kind::Press, b, comp, x, y},
                  {HudPointerEvent::Kind::Release, b, comp, x, y},
                  {HudPointerEvent::Kind::Click, b, comp, x, y}};
        ri.world.mouse_x = x;
        ri.world.mouse_y = y;
        std::vector<commands::EventData> cmds;
        std::vector<HudAction> acts;
        hud.update_input(ri, shift, false, 2.0, cmds, &acts);
        return std::pair{std::move(cmds), std::move(acts)};
    };
    CHECK2(hud.hit_test(center_px("special_button_00").first, center_px("special_button_00").second) == t.find("special_button_00"));
    {
        auto [cmds, acts] = click("special_button_00", Button::Left);
        CHECK2(cmds.size() == 1 && acts.empty());
        if (cmds.size() == 1) {
            const uint32_t users[3] = {20, 21, 22};
            CHECK2(cmds[0] == ability_mode_event(users, 7, true));
            CHECK2(cmds[0].u("count") == 3 && cmds[0].ids("units") == (std::vector<uint32_t>{20, 21, 22}));
        }
    }
    {
        auto [cmds, acts] = click("special_button_00", Button::Right);
        const uint32_t users[3] = {20, 21, 22};
        CHECK2(cmds.size() == 1 && cmds[0] == ability_autofire_event(users, 7, true));
    }
    {
        auto [cmds, acts] = click("special_button_01", Button::Left);
        CHECK2(cmds.empty() && acts.size() == 1 && acts[0].kind() == HudAction::Kind::BeginAbilityTargeting &&
               acts[0].as<hud_act::BeginAbilityTargeting>()->ability_type == 12 &&
               acts[0].as<hud_act::BeginAbilityTargeting>()->users == (std::vector<uint32_t>{22}));
    }
    {
        // QA D5: a disabled ability keeps its icon, dimmed, over the dark back (one quad; none while it is enabled).
        const auto dimmed_icons = [&hud] {
            size_t n = 0;
            for (uint32_t l = 0; l < kHudLayers; ++l)
                for (const HudQuad& q : hud.draw_list().items(l, HudList::Alpha))
                    if (q.color == (Rgba8{128, 128, 128, 255})) ++n;
            return n;
        };
        CHECK2(dimmed_icons() == 0);
        TacticalHudFrame off = fr;
        off.providers.abilities = [](const SelectedGroup&, std::vector<HudAbility>& out) {
            HudAbility a;
            a.ability_type = 7;
            a.icon = "i_icon_unit.tga";
            a.enabled = false;
            out.push_back(a);
        };
        hud.build(off, units, types);
        CHECK2(hud.stats().ability_buttons == 1 && dimmed_icons() == 1);
        hud.build(fr, units, types);  // back to the enabled buttons for the clicks below
    }
    {
        std::vector<std::string> cancel_sfx;  // Cancel_Production plays GUI_Cancel_SFX
        hud.set_sfx_hook([&](std::string_view e, int32_t) { cancel_sfx.emplace_back(e); });
        auto [cmds, acts] = click("tqueue00", Button::Left);
        CHECK2(cmds.empty() && acts.size() == 1 && acts[0].kind() == HudAction::Kind::TacticalCancel &&
               acts[0].as<hud_act::TacticalCancel>()->location == 900 && acts[0].as<hud_act::TacticalCancel>()->type_index == 33 &&
               acts[0].as<hud_act::TacticalCancel>()->queue == 1 && acts[0].as<hud_act::TacticalCancel>()->index == 1);
        CHECK2(std::count(cancel_sfx.begin(), cancel_sfx.end(), std::string("GUI_Cancel_SFX")) == 1);
        hud.set_sfx_hook({});
    }
    {  // Tactical buy buttons: Build_00 enabled (cost text2), Build_01 blocked by funds (disabled, tooltip index 2).
        const HudBuildOption opts[2] = {{41, "i_button_hologram.tga", 1200, 0, HudBuildOption::Block::None},
                                        {42, "i_button_hologram.tga", 3500, 2, HudBuildOption::Block::Funds}};
        TacticalHudFrame f3 = fr;
        f3.builder = 777;
        f3.build_options = opts;
        f3.has_build_anchor = true;  // Build_00 at anchor + (-54, -67)
        f3.build_anchor_px = hud.canvas().canvas_to_pixel(100.0f, 200.0f);
        hud.build(f3, units, types);
        CHECK2(hud.stats().build_options == 2);
        const ButtonRuntime* b0 = hud.buttons().find_state(static_cast<uint32_t>(t.find("Build_00")));
        const ButtonRuntime* b1 = hud.buttons().find_state(static_cast<uint32_t>(t.find("Build_01")));
        CHECK2(b0 && b1 && b0->text2 == U"1200" && !b0->disabled && b0->tooltip_index == -1 &&
               b1->disabled && b1->tooltip_index == 2 && b1->text == U"2");
        auto buy_click = [&](const char* name, Button b) {
            const int32_t ci = t.find(name);
            Vec2f c{-1e9f, -1e9f};
            for (const HudHitBox& h : hud.hit_boxes())
                if (h.component == ci) c = {0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y)};
            const Vec2f px = hud.canvas().canvas_to_pixel(c.x, c.y);
            const auto x = static_cast<int32_t>(px.x), y = static_cast<int32_t>(px.y);
            CHECK2(hud.hit_test(x, y) == ci);
            RoutedInput ri;
            ri.hover_component = ci;
            ri.hud = {{HudPointerEvent::Kind::Press, b, ci, x, y}, {HudPointerEvent::Kind::Release, b, ci, x, y},
                      {HudPointerEvent::Kind::Click, b, ci, x, y}};
            std::vector<commands::EventData> cmds;
            std::vector<HudAction> acts;
            hud.update_input(ri, false, false, 3.0, cmds, &acts);
            CHECK2(cmds.empty());
            return acts;
        };
        std::vector<HudAction> a = buy_click("Build_00", Button::Left);
        CHECK2(a.size() == 1 && a[0].kind() == HudAction::Kind::TacticalBuy && a[0].as<hud_act::TacticalBuy>()->builder == 777 &&
               a[0].as<hud_act::TacticalBuy>()->type_index == 41);
        CHECK2(buy_click("Build_01", Button::Left).empty());   // disabled
        CHECK2(buy_click("Build_00", Button::Right).empty());
        bool at = false;
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == t.find("Build_00"))
                at = near2(0.5f * (h.min.x + h.max.x), 100.0f - 54.0f + 1.0f, 0.01f) && near2(0.5f * (h.min.y + h.max.y), 200.0f - 67.0f - 4.0f, 0.01f);
        CHECK2(at);
        hud.build(fr, units, types);  // no builder: no buttons
        CHECK2(hud.stats().build_options == 0);
    }
    {
        CHECK2(hud.reinforce_list_open());  // #463: opened above
        auto [cmds, acts] = click("r_0000", Button::Left);
        // Press and release in one frame never arm the next world click.
        CHECK2(cmds.empty() && acts.empty() && !hud.dragged_reinforcement());
        // #1603: the pad owns the entire drag. The router never clicks the world on release.
        InputRouter router;
        RouteHooks hooks;
        hooks.hud_hit = [&](int32_t x, int32_t y) { return hud.hit_test(x, y); };
        InputFrame raw;
        raw.mouse_inside = true;
        const auto [x, y] = center_px("r_0000");
        raw.mouse_x = x;
        raw.mouse_y = y;
        raw.buttons_down = button_bit(Button::Left);
        RoutedInput ri;
        router.route(raw, hooks, ri);
        acts.clear();
        hud.update_input(ri, false, false, 3.0, cmds, &acts);
        CHECK2(hud.dragged_reinforcement() == 555);
        CHECK2(acts.size() == 1 && acts[0].as<hud_act::BeginReinforcement>() &&
               acts[0].as<hud_act::BeginReinforcement>()->reserve == 555);
        raw.buttons_down = 0;
        raw.mouse_x = 400;
        raw.mouse_y = 300;
        router.route(raw, hooks, ri);
        CHECK2(ri.hover_component < 0 && ri.world.buttons_released == 0);
        acts.clear();
        hud.update_input(ri, false, false, 3.1, cmds, &acts);
        CHECK2(cmds.empty() && acts.empty() && !hud.dragged_reinforcement() && hud.reinforce_list_open());
        // #1774: right click has no reserve action, even when fleet groups are enabled.
        auto [rc, ra] = click("r_0000", Button::Right);
        CHECK2(rc.empty() && ra.empty() && !hud.dragged_reinforcement());
        const commands::EventData re = reinforce_event(555, {10, 20, 0});
        CHECK2(re.type() == commands::EventType::Reinforce && re.u("unit") == 555 && re.valid());
    }
    {
        auto [cmds, acts] = click("b_retreat", Button::Left);
        CHECK2(cmds.size() == 1 && cmds[0] == commands::ev::retreat(true));
    }
    {
        auto [cmds, acts] = click("b_option_t", Button::Left);
        CHECK2(cmds.empty() && acts.size() == 1 && acts[0].kind() == HudAction::Kind::Button &&
               acts[0].as<hud_act::ButtonPress>()->id == CommandButton::OptionsMenu && acts[0].component_name == "b_option_t");
    }
    {
        auto [cmds, acts] = click("s_select_00", Button::Left, true);  // shift: drop group 0 (ids 20, 21)
        CHECK2(cmds.size() == 1 && cmds[0] == commands::ev::select({22}));
    }
    {
        // Radar: left press = camera jump to the point under the cursor; right click = move there + its MoveAck (#847).
        const ComponentPlacement& rp = hud.layout().placement(static_cast<uint32_t>(t.find("radar")));
        const RadarView& rv = hud.radar_view();
        CHECK2(rv.valid() && near2(rv.center.x, rp.center.x));
        const Vec2f target = rv.to_canvas(250, -500);
        const Vec2f px = hud.canvas().canvas_to_pixel(target.x, target.y);
        const auto x = static_cast<int32_t>(px.x), y = static_cast<int32_t>(px.y);
        RoutedInput ri;
        ri.hover_component = hud.hit_test(x, y);
        CHECK2(ri.hover_component == t.find("radar"));
        ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, ri.hover_component, x, y}};
        ri.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
        ri.world.mouse_x = x;
        ri.world.mouse_y = y;
        std::vector<commands::EventData> cmds;
        std::vector<HudAction> acts;
        hud.update_input(ri, false, false, 3.0, cmds, &acts);
        CHECK2(acts.size() == 1 && acts[0].kind() == HudAction::Kind::RadarCameraJump &&
               near2(acts[0].as<hud_act::RadarCameraJump>()->x, 250, 15) && near2(acts[0].as<hud_act::RadarCameraJump>()->y, -500, 15));
        // #1054 (0x2f6c30 [H]): held, the cursor 10 px from the press -> nothing yet (12 px threshold); 20 px -> a drag,
        // the camera follows; the release over the radar jumps to the release point (0x346880).
        ri.hud.clear();
        ri.world.mouse_x = x + 10;
        acts.clear();
        hud.update_input(ri, false, false, 3.1, cmds, &acts);
        CHECK2(acts.empty());
        ri.world.mouse_x = x + 20;
        hud.update_input(ri, false, false, 3.15, cmds, &acts);
        CHECK2(acts.size() == 1 && acts[0].as<hud_act::RadarCameraJump>() && acts[0].as<hud_act::RadarCameraJump>()->x > 250);
        ri.world.mouse_x = x + 11;  // a drag keeps following, also back inside the threshold
        acts.clear();
        hud.update_input(ri, false, false, 3.17, cmds, &acts);
        CHECK2(acts.size() == 1);
        ri.hud = {{HudPointerEvent::Kind::Release, Button::Left, ri.hover_component, x, y}};
        ri.owner[static_cast<size_t>(Button::Left)] = PointerTarget::None;
        acts.clear();
        hud.update_input(ri, false, false, 3.2, cmds, &acts);
        CHECK2(acts.size() == 1 && cmds.empty() && near2(acts[0].as<hud_act::RadarCameraJump>()->x, 250, 15));
        // A click within one frame (press + release + click): the camera jumps (press and release at the point).
        ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, ri.hover_component, x, y},
                  {HudPointerEvent::Kind::Release, Button::Left, ri.hover_component, x, y},
                  {HudPointerEvent::Kind::Click, Button::Left, ri.hover_component, x, y}};
        acts.clear();
        hud.update_input(ri, false, false, 3.25, cmds, &acts);
        CHECK2(!acts.empty() && cmds.empty());
        for (const HudAction& a : acts)
            CHECK2(a.as<hud_act::RadarCameraJump>() && near2(a.as<hud_act::RadarCameraJump>()->x, 250, 15) &&
                   near2(a.as<hud_act::RadarCameraJump>()->y, -500, 15));
        acts.clear();
        ri.hud = {{HudPointerEvent::Kind::Press, Button::Right, ri.hover_component, x, y},
                  {HudPointerEvent::Kind::Release, Button::Right, ri.hover_component, x, y},
                  {HudPointerEvent::Kind::Click, Button::Right, ri.hover_component, x, y}};
        hud.update_input(ri, false, false, 3.3, cmds, &acts);
        CHECK2(cmds.size() == 1 && cmds[0].type() == commands::EventType::MoveToPosition && acts.empty());
        CHECK2(cmds[0].u("flags") == move_flag::kPlayerOrder && near2(cmds[0].f("x"), 250, 15) && near2(cmds[0].f("y"), -500, 15));
        std::vector<MoveAck> acks = hud.take_move_acks();
        CHECK2(acks.size() == 1 && near2(acks[0].point.x, cmds[0].f("x"), 0.5f) && near2(acks[0].point.y, cmds[0].f("y"), 0.5f) &&
               acks[0].space && !acks[0].attack && !acks[0].guard && !acks[0].double_click);
        CHECK2(acks[0].radar() == AckRadar::Click && acks[0].effect() == AckEffect::Move && hud.take_move_acks().empty());
        // Ctrl: an attack move (flags 0x05, Default_Attack_Click); Ctrl+Alt: a guard move (0x06, the guard particle).
        cmds.clear();
        hud.update_input(ri, false, true, 3.4, cmds, &acts);
        acks = hud.take_move_acks();
        CHECK2(cmds.size() == 1 && cmds[0].u("flags") == (move_flag::kPlayerOrder | move_flag::kAttackMove) && acks.size() == 1 &&
               acks[0].attack && acks[0].radar() == AckRadar::AttackClick && acks[0].effect() == AckEffect::AttackMove);
        cmds.clear();
        ri.world.keys_down.set(vk::kAlt);
        hud.update_input(ri, false, true, 3.5, cmds, &acts);
        acks = hud.take_move_acks();
        CHECK2(cmds.size() == 1 && cmds[0].u("flags") == (move_flag::kPlayerOrder | move_flag::kGuardMove) && acks.size() == 1 &&
               acks[0].guard && !acks[0].attack && acks[0].effect() == AckEffect::GuardMove);
        ri.world.keys_down.set(vk::kAlt, false);
        CHECK2(acts.empty());
    }
    // Tooltip: hover b_retreat past the delay -> drawn on the next build.
    {
        const auto [x, y] = center_px("b_retreat");
        RoutedInput ri;
        ri.hover_component = hud.hit_test(x, y);
        std::vector<commands::EventData> cmds;
        hud.update_input(ri, false, false, 10.0, cmds);
        hud.update_input(ri, false, false, 10.5, cmds);
        fr.time = 10.5;
        fr.cursor_px = {static_cast<float>(x), static_cast<float>(y)};
        hud.build(fr, units, types);
        CHECK2(hud.stats().tooltip && hud.tooltip().component() == t.find("b_retreat"));
        // #71 t06 (legacy docs/re/HUD_GAPS.md §2.1 [H]): none while the pause banner (a HUD modal) is up.
        fr.paused = true;
        fr.pause_banner = true;
        hud.build(fr, units, types);
        CHECK2(!hud.stats().tooltip && !hud.tooltip().active());
        hud.update_input(ri, false, false, 10.6, cmds);  // input between builds keeps it off
        CHECK2(!hud.tooltip().active());
        fr.paused = false;
        hud.build(fr, units, types);
        CHECK2(hud.stats().tooltip && hud.tooltip().component() == t.find("b_retreat"));
    }
    // Determinism of the full stage-2 draw list.
    const uint64_t d1 = hud.draw_list().digest();
    hud.build(fr, units, types);
    CHECK2(hud.draw_list().digest() == d1);
}

}  // namespace

int run_stage2_tests() {
    const bool do_syn = alamo::test::run_synthetic_part();
    const bool do_retail = alamo::test::run_retail_part();
#ifdef ALAMO_UI_HAVE_ASSETS
    if (do_syn) {
        test_shell_models();
        test_garrison_board_opacity();
        test_shell_pick();
    }
#ifdef ALAMO_UI_HAVE_VFS
    if (do_retail) {
        test_real_shell();
        test_real_shell_fleet_tabs();
    }
#endif
#else
    if (do_syn || do_retail) std::printf("stage 2: alamo_assets not configured, shell tests skipped\n");
#endif
    if (do_syn) {
        test_hotkeys();
        test_wrap();
        test_offset_render_lines();
        test_command_bar();
        test_buttons();
        test_radar();
        test_markers();
        test_reinforcement_tray();
        test_tactical_stage2();
        test_tactical_fleet_tabs_fallback();  // #598
        test_order_buttons();
        test_bombing_run_button();
        test_bombard_switch();
        test_tsw_switch();
        test_garrison_respawn_counter();  // #474
        test_wing_buttons();
        test_tactical_sell_button();  // #477
        test_ability_palette();       // #296
        test_bribe_display();         // #296
        test_fly_texts();             // #664
        test_upgrade_sidebar_draw();  // #478
        test_build_option_row();  // #1841
        test_drag_box();
    }
    return g_fail2;
}
