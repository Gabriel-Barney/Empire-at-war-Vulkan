// alamo_ui_organizer_tests (CPU, synthetic data): which fleet fills which pane of the fleet organiser
// (legacy docs/re/UI.md §7). The three panes q1 / q2 / q3 always exist; the HUD fills them by the fleets' orbit slots and the
// orbit owner, not by provider order; foreign units are drawn but inert. No game data needed.
#include "test_gui_screens_common.hpp"
#include "alamo/test/runner.hpp"

namespace {

using namespace test_gui_screens_t;

constexpr int kPad = 3;  // unit pads per pane in the synthetic table (q{n}_0001 .. q{n}_0003; q{n}_0000 is the header pad, legacy docs/re/UI.md §7.4)

// #75 t06: the organiser shell's tab components, as in CommandBarComponents.xml (fonts, the stealth / raid marker) and the
// components the port does not drive.
std::string organizer_shell_xml() {
    std::string x = "<CommandBarComponent Name=\"i_main_organize\"><Type>Shell</Type><Model_Name>i_galactic_organize.alo</Model_Name></CommandBarComponent>\n";
    for (int n = 1; n <= 3; ++n) {
        x += "<CommandBarComponent Name=\"text_fleet" + std::to_string(n) +
             "\"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>10</Font_Point_Size></CommandBarComponent>\n";
        x += "<CommandBarComponent Name=\"icon_fleet0" + std::to_string(n) +
             "\"><Type>TextButton</Type><Icon_Alternate_Texture_Name>i_stealth.tga i_raid.tga</Icon_Alternate_Texture_Name>"
             "<Tooltip_Text>TEXT_STEALTH_FLEET TEXT_RAID_FLEET</Tooltip_Text></CommandBarComponent>\n";
    }
    for (const char* n : {"Slot_00", "space_Pad_1", "space_Pad_02"})
        x += std::string("<CommandBarComponent Name=\"") + n + "\"><Type>TextButton</Type><Blank_Texture_Name>i_frame.tga</Blank_Texture_Name></CommandBarComponent>\n";
    return x;
}

std::string organizer_xml(bool shell = false) {
    std::string x = "<CommandBarComponents>\n";
    if (shell) x += organizer_shell_xml();
    auto add = [&](const std::string& name) {
        x += "<CommandBarComponent Name=\"" + name +
             "\"><Type>TextButton</Type><Blank_Texture_Name>i_frame.tga</Blank_Texture_Name>"
             "<Selected_Texture_Name>i_selected.tga</Selected_Texture_Name>"
             "<Mouse_Over_Texture_Name>i_over.tga</Mouse_Over_Texture_Name><Drag_And_Drop>True</Drag_And_Drop>";
        if (name.starts_with("Pad_")) x += "<Tooltip_Text>TEST_FREE_CELL</Tooltip_Text>";
        x += "</CommandBarComponent>\n";
    };
    for (int n = 1; n <= 3; ++n) {
        add("q" + std::to_string(n) + "_fleet");
        for (int c = 0; c <= kPad; ++c) add("q" + std::to_string(n) + "_000" + std::to_string(c));
    }
    for (int k = 0; k < 3; ++k)  // #1083 the board's garrison pads (retail: Pad_00..09, Drag_And_Drop)
        add("Pad_0" + std::to_string(k));
    x += "<CommandBarComponent Name=\"g_planet_fleet\"><Type>Icon</Type>"
         "<Icon_Alternate_Texture_Name>i_emblem.tga</Icon_Alternate_Texture_Name></CommandBarComponent>";
    return x + "</CommandBarComponents>";
}

// A fleet of `units` units whose icons are "i_<fleet>_<n>.tga" (so a pad says which fleet it shows).
GalacticFleet make_fleet(uint32_t id, int32_t slot, bool enemy, uint32_t units) {
    GalacticFleet f;
    f.fleet = id;
    f.slot = slot;
    f.enemy = enemy;
    for (uint32_t u = 0; u < units; ++u) f.units.push_back({id * 10 + u + 1, "i_" + std::to_string(id) + "_" + std::to_string(u) + ".tga", 1, false});
    return f;
}

struct Env {
    ComponentTable table;
    TextureAtlas atlas;
    std::unique_ptr<GlyphRasterizer> raster = make_box_rasterizer();
    FontCache fonts{*raster};
    GalacticHud hud;
    GalacticHudFrame frame;
    std::vector<GalacticPlanetInfo> planets;
    GalacticCameraController cam;

    explicit Env(bool shell = false) {
        const std::string xml = organizer_xml(shell);
        const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "organizer.xml");
        table.parse(doc.root());
        atlas.texture_width = atlas.texture_height = 128;
        atlas.add({"i_frame.tga", 0, 0, 40, 40, true});
        atlas.add({"i_over.tga", 0, 64, 30, 30, true});
        atlas.add({"i_selected.tga", 32, 64, 30, 30, true});
        atlas.add({"i_emblem.tga", 40, 0, 32, 32, true});
        atlas.add({"i_stealth.tga", 72, 0, 20, 20, true});
        atlas.add({"i_raid.tga", 92, 0, 20, 20, true});
        for (uint32_t id = 900; id < 912; ++id)
            for (uint32_t u = 0; u < 4; ++u) atlas.add({"i_" + std::to_string(id) + "_" + std::to_string(u) + ".tga", 0, 0, 30, 30, true});
        hud.init(table, atlas, fonts);
        if (shell) {
            // The retail i_galactic_organize.alo bones of pane 1 and the undriven components (pane 2 / 3 likewise, shifted).
            auto bone = [](std::string n, float x, float y) {
                ShellBone b;
                b.name = std::move(n);
                b.x = x;
                b.y = y;
                return b;
            };
            std::vector<ShellBone> bones;
            for (int n = 1; n <= 3; ++n) {
                const float dx = 347.0f * static_cast<float>(n - 1);
                bones.push_back(bone("Text_Fleet" + std::to_string(n), -471.0f + dx, 90.0f));
                bones.push_back(bone("icon_fleet0" + std::to_string(n), -494.0f + dx, 90.0f));
                bones.push_back(bone("q" + std::to_string(n) + "_fleet", -231.0f + dx, -606.0f));
            }
            bones.push_back(bone("Slot_00", -230.0f, 35.0f));
            bones.push_back(bone("space_Pad_1", -481.0f, 40.0f));
            bones.push_back(bone("space_Pad_02", -481.0f, -13.0f));
            for (int k = 0; k < 3; ++k) {
                auto pad = bone("Pad_0" + std::to_string(k), -100.0f + 60.0f * static_cast<float>(k), -150.0f);
                pad.half_size = {21.5f, 21.5f};  // TR I_GALACTIC_ORGANIZE.alo
                pad.rect_center = {2.0f, 1.0f};
                bones.push_back(pad);
            }
            hud.layout().set_shell_bones(static_cast<uint32_t>(table.find("i_main_organize")), std::move(bones));
        }
        hud.resize(1024, 768);
        planets.resize(2);
        planets[0].planet = 100;
        planets[0].position = {200, 100, 0};
        planets[0].selected = true;
        planets[1].planet = 101;
        planets[1].position = {350, 200, 0};
        frame.view = make_view(cam.params(4.0f / 3.0f), 1024, 768);
    }
    // Feed `fleets` (in this order) for the selected planet, whose orbit is the local player's or not, and build.
    void build(std::vector<GalacticFleet> fleets, bool orbit_local) {
        planets[0].orbit_local = orbit_local;
        frame.planets = planets;
        frame.providers.fleets = [fleets = std::move(fleets)](uint32_t, std::vector<GalacticFleet>& out) { out.insert(out.end(), fleets.begin(), fleets.end()); };
        hud.build(frame);
    }
    int32_t id(const std::string& name) const { return table.find(name); }
    static std::string pad_name(int pane, int pad) { return "q" + std::to_string(pane + 1) + "_000" + std::to_string(pad + 1); }
    bool frame_at(const std::string& name, uint32_t layer, float u) const {
        const auto px = center_px(name);
        const auto center = hud.canvas().pixel_to_canvas(px.x, px.y);
        for (const auto& q : hud.draw_list().items(layer, HudList::Additive))
            if (std::fabs(q.uv0.x - u) < 0.01f && std::fabs(q.uv0.y - 0.5f) < 0.01f &&
                std::fabs(0.5f * (q.min.x + q.max.x) - center.x) < 0.01f &&
                std::fabs(0.5f * (q.min.y + q.max.y) - center.y) < 0.01f) return true;
        return false;
    }
    bool hidden(const std::string& name) {
        const ButtonRuntime* r = hud.buttons().find_state(static_cast<uint32_t>(id(name)));
        return r == nullptr || r->hidden;
    }
    // The icon of a shown unit pad, "" when hidden.
    std::string icon(int pane, int pad) {
        const std::string n = pad_name(pane, pad);
        if (hidden(n)) return {};
        return hud.buttons().find_state(static_cast<uint32_t>(id(n)))->icon_override;
    }
    int filled(int pane) {
        int n = 0;
        for (int p = 0; p < kPad; ++p) n += hidden(pad_name(pane, p)) ? 0 : 1;
        return n;
    }
    bool header_shown(int pane) { return !hidden("q" + std::to_string(pane + 1) + "_fleet"); }
    Vec2f center_px(const std::string& name) const {
        const int32_t c = id(name);
        for (const HudHitBox& h : hud.hit_boxes())
            if (h.component == c) return hud.canvas().canvas_to_pixel(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y));
        return Vec2f{-1, -1};
    }
    // Press `from`, start the drag, rebuild (the empty pads appear, legacy docs/re/UI.md §7.3), move onto `to_name`'s pad, release; the
    // commands the drop issued.
    std::vector<commands::EventData> drag(const std::string& from, const std::string& to_name, bool* valid = nullptr) {
        const int32_t fc = id(from), tc = id(to_name);
        const Vec2f p = center_px(from);
        CHECK(p.x >= 0);
        std::vector<commands::EventData> out;
        RoutedInput r;
        r.world.mouse_x = static_cast<int32_t>(p.x);
        r.world.mouse_y = static_cast<int32_t>(p.y);
        r.hover_component = fc;
        r.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
        r.hud = {{HudPointerEvent::Kind::Press, Button::Left, fc, r.world.mouse_x, r.world.mouse_y}};
        hud.update_input(r, false, false, 1.0, out);
        r.hud.clear();
        r.world.mouse_x += 10;
        hud.update_input(r, false, false, 1.05, out);
        CHECK(hud.drag().active);
        hud.build(frame);
        const Vec2f to = center_px(to_name);
        CHECK(to.x >= 0);
        r.world.mouse_x = static_cast<int32_t>(to.x);
        r.world.mouse_y = static_cast<int32_t>(to.y);
        r.hover_component = tc;
        hud.update_input(r, false, false, 1.1, out);
        CHECK(hud.drag().active);
        if (valid) *valid = hud.drag().valid;
        r.owner = {};
        r.hud = {{HudPointerEvent::Kind::Release, Button::Left, tc, r.world.mouse_x, r.world.mouse_y}};
        hud.update_input(r, false, false, 1.2, out);
        CHECK(!hud.drag().active);
        hud.build(frame);
        return out;
    }
    std::vector<HudAction> click(const std::string& name, double now = 2.0) {
        const int32_t c = id(name);
        std::vector<commands::EventData> cmds;
        std::vector<HudAction> acts;
        RoutedInput r;
        r.hover_component = c;
        r.hud = {{HudPointerEvent::Kind::Press, Button::Left, c, 0, 0}, {HudPointerEvent::Kind::Release, Button::Left, c, 0, 0},
                 {HudPointerEvent::Kind::Click, Button::Left, c, 0, 0}};
        hud.update_input(r, false, false, now, cmds, &acts);
        CHECK(cmds.empty());
        return acts;
    }
};

// Name the source and the drawn target. Preview must have the same verdict as release and leave no commands.
void test_named_drops() {
    GalacticFleetOrganiser organiser;
    GalacticHudFrame frame;
    organiser.begin_frame(frame, 100);
    GalacticDrag unit;
    unit.origin = 100;
    unit.fleet_index = 0;
    unit.fleet = 900;
    unit.unit = 9001;
    unit.stackable = true;
    unit.stack = {9001, 9002};
    std::vector<commands::EventData> out;
    auto drop = [&](const GalacticDrag& source, GalacticFleetOrganiser::Hit target, bool ctrl = false) {
        out.clear();
        const bool preview = organiser.drop(source, target, ctrl);
        CHECK(organiser.drop(source, target, ctrl, &out) == preview);
        return preview;
    };

    GalacticFleetOrganiser::PadSlot pad;
    pad.planet = 100;
    pad.fleet_index = 1;
    pad.fleet = 901;
    CHECK(drop(unit, {.pad = &pad}, true));
    CHECK(out.size() == 2 && out[0] == fleet_management_event(commands::kFleetMerge, 901, 900, 9001) &&
          out[1] == fleet_management_event(commands::kFleetMerge, 901, 900, 9002));
    pad.foreign = true;
    CHECK(!drop(unit, {.pad = &pad}) && out.empty());
    pad.foreign = false;
    pad.lead_pad = true;
    CHECK(drop(unit, {.pad = &pad}) && out.size() == 2 && out[1] == commands::ev::set_gui_index(9001, commands::kPathfinderGuiIndex));
    unit.no_lead = true;
    CHECK(!drop(unit, {.pad = &pad}) && out.empty());

    GalacticFleetOrganiser::StackHit slot;
    slot.planet = 101;
    slot.slot = 2;
    CHECK(!drop(unit, {.stack = &slot}) && out.empty());
    slot.destination = true;
    auto move = fleet_management_event(commands::kFleetMoveNew, 100, 900, 9001, 101);
    move.set("b", 2u);
    CHECK(drop(unit, {.stack = &slot}) && out.size() == 1 && out[0] == move);
    // The same pane at a different selected planet cannot substitute for the one pressed.
    organiser.begin_frame(frame, 102);
    CHECK(!drop(unit, {.stack = &slot}) && out.empty());

    frame.slot_sources = {{true, 900, 0, 101, {}, true}, {true, 901, 0, 101, {}, true}};
    organiser.begin_frame(frame, 101);
    slot.slot = 0;
    out.clear();
    CHECK(!organiser.highlight(slot));
    CHECK(organiser.order_stack(slot, Button::Right, out) && out.empty());
    slot.slot = 2;
    CHECK(organiser.highlight(slot));
    CHECK(organiser.order_stack(slot, Button::Right, out) && out.size() == 2);
    CHECK(out.size() == 2 && out[0] == fleet_management_event(commands::kFleetMerge, 900, 901, commands::kNoObject));
    frame.slot_sources.clear();

    GalacticDrag fleet;
    fleet.fleet_index = kMapFleetIndex;
    fleet.fleet = 900;
    fleet.planet = 100;
    fleet.merged_fleets = {901};
    CHECK(drop(fleet, {.stack = &slot}) && out.size() == 3 &&
          out[0] == fleet_management_event(commands::kFleetMerge, 900, 901, commands::kNoObject) &&
          out[2] == commands::ev::move_object_to_object(900, 101));

    frame.advanced_map_open = true;
    frame.planet_map.planet = 100;
    organiser.begin_frame(frame, 100);
    GalacticDrag structure;
    structure.origin = 100;
    structure.fleet_index = kMapBuildPadIndex;
    structure.component = 1;
    structure.map_tag = 1;
    structure.map_marker = 40;
    structure.unit = 51;
    GalacticFleetOrganiser::PadSlot other;
    other.planet = 100;
    other.fleet_index = kMapBuildPadIndex;
    other.component = 2;
    other.build_target = true;
    other.map_marker = 41;
    other.unit = 52;
    other.map_tag = 2;
    CHECK(!drop(structure, {.pad = &other}) && out.empty());
    other.map_tag = 1;
    CHECK(drop(structure, {.pad = &other}) && out.size() == 2 &&
          out[0] == commands::ev::set_marker_id(51, 41) && out[1] == commands::ev::set_marker_id(52, 40));
    other.planet = 101;
    CHECK(!drop(structure, {.pad = &other}) && out.empty());
}

void test_redraw_during_press() {
    Env env;
    env.build({make_fleet(900, 0, false, 1), make_fleet(901, 1, false, 1)}, true);
    std::vector<commands::EventData> out;
    RoutedInput input;
    input.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
    input.hover_component = env.id("q1_0001");
    input.hud = {{HudPointerEvent::Kind::Press, Button::Left, input.hover_component, 0, 0}};
    env.hud.update_input(input, false, false, 1.0, out);
    // Before the pointer crosses the drag threshold, another fleet occupies the same component.
    env.build({make_fleet(902, 0, false, 1), make_fleet(901, 1, false, 1)}, true);
    input.hud.clear();
    input.world.mouse_x = GalacticHud::kDragThresholdPx + 1;
    input.hover_component = env.id("q2_0001");
    env.hud.update_input(input, false, false, 1.1, out);
    CHECK(env.hud.drag().valid && env.hud.drag().unit == 9001 && env.hud.drag().fleet == 900);
    input.hud = {{HudPointerEvent::Kind::Release, Button::Left, input.hover_component, input.world.mouse_x, 0}};
    env.hud.update_input(input, false, false, 1.2, out);
    CHECK(out.size() == 1 && out[0] == fleet_management_event(commands::kFleetMerge, 901, 900, 9001));
}

// #1083 (0x3e3a20 -> 0x3095c0 [H]): the garrison stands on the board, one unit per Pad_NN in feed order, "big_" art when
// the atlas has it; unseen contents show i_button_unknown and give no unit pop-up; nothing without garrison_shown or with
// the organiser closed. A pad of the local player's own unit is a land drag source (Pad_NN Drag_And_Drop): a drop on an
// own fleet's pad launches the unit into that fleet; another owner's pad (0x347b20 disables it) is not.
void test_garrison() {
    Env e(true);
    e.atlas.add({"big_i_atst.tga", 64, 64, 50, 50, true});
    std::vector<GalacticFleetSlot> garrison = {{501, "i_atst.tga"}, {502, "i_veers.tga"}};
    garrison[1].foreign = true;
    e.frame.garrison = garrison;
    e.frame.garrison_shown = true;
    e.frame.garrison_known = true;
    auto icon = [&](const char* n) { return e.hidden(n) ? std::string() : e.hud.buttons().find_state(static_cast<uint32_t>(e.id(n)))->icon_override; };
    e.build({}, true);
    CHECK(icon("Pad_00") == "big_i_atst.tga" && icon("Pad_01") == "i_veers.tga" && e.hidden("Pad_02"));
    CHECK(e.hud.stats().garrison_pads == 2 && e.hud.draggable(e.id("Pad_00")) && !e.hud.draggable(e.id("Pad_01")));
    const auto& pad = e.hud.layout().placement(static_cast<uint32_t>(e.id("Pad_00")));
    bool found = false;
    for (const auto& q : e.hud.draw_list().items(2, HudList::Alpha)) {
        if (q.uv0.x < 0.49f || q.uv0.y < 0.49f) continue;
        CHECK(std::fabs(q.min.x - pad.rect_center.x + 21.5f) < 0.01f);
        CHECK(std::fabs(q.max.y - pad.rect_center.y - 21.5f) < 0.01f);
        found = true;
    }
    CHECK(found);
    for (const auto* name : {"Pad_00", "Pad_01"}) {
        const auto px = e.center_px(name);
        CHECK(e.hud.hit_test(static_cast<int32_t>(px.x), static_cast<int32_t>(px.y)) == e.id(name));
    }
    GalacticHud::PadSubject ps;
    CHECK(e.hud.pad_subject(e.id("Pad_01"), ps) && ps.object == 502);
    // Hovering an occupied pad shows the unit, without "Open Base Garrison Slot".
    RoutedInput hover;
    hover.hover_component = e.id("Pad_00");
    std::vector<commands::EventData> out;
    e.hud.update_input(hover, false, false, 0.0, out);
    e.frame.time = 5.0;
    e.build({}, true);
    CHECK(!e.hud.stats().tooltip && e.hud.pad_subject(hover.hover_component, ps) && ps.object == 501);
    const auto clicks = e.click("Pad_00");
    CHECK(clicks.size() == 1 && clicks[0].as<hud_act::GalacticSelect>() &&
          clicks[0].as<hud_act::GalacticSelect>()->ids == std::vector<uint32_t>{501});
    CHECK(e.click("Pad_01").empty() && e.hidden("Pad_02"));
    garrison[0].selected = true;
    e.build({}, true);
    CHECK(e.frame_at("Pad_00", 2, 0.25f));
    garrison[0].selected = false;
    e.build({make_fleet(900, 0, false, 1)}, true);
    bool valid = false;
    const std::vector<commands::EventData> o = e.drag("Pad_00", "q1_0001", &valid);
    CHECK(valid && o.size() == 1 && o[0] == fleet_management_event(commands::kFleetLaunch, 900, commands::kNoObject, 501));
    e.frame.garrison_known = false;  // only the count is seen
    e.build({}, true);
    CHECK(icon("Pad_00") == "i_button_unknown.tga" && icon("Pad_01") == "i_button_unknown.tga" && !e.hud.pad_subject(e.id("Pad_00"), ps));
    CHECK(!e.hud.draggable(e.id("Pad_00")));
    e.frame.garrison_shown = false;
    e.build({}, true);
    CHECK(e.hidden("Pad_00") && e.hidden("Pad_01") && e.hud.stats().garrison_pads == 0);
    e.frame.garrison_shown = true;
    e.frame.organize_open = false;
    e.build({}, true);
    CHECK(e.hidden("Pad_00") && e.hidden("Pad_01"));
}

// legacy docs/re/UI.md §7.1: three panes whatever the fleet count; one fleet in slot 1 fills pane 1 only.
void test_one_fleet() {
    Env e;
    e.build({make_fleet(900, 1, false, 2)}, true);
    CHECK(e.hud.stats().organize_shown);
    CHECK(e.filled(0) == 0 && e.filled(1) == 2 && e.filled(2) == 0);
    CHECK(!e.header_shown(0) && e.header_shown(1) && !e.header_shown(2));
    CHECK(e.icon(1, 0) == "i_900_0.tga" && e.icon(1, 1) == "i_900_1.tga");
    CHECK(e.hud.stats().fleet_slots == 2);
    // No fleet at all: all three panes empty, the organiser still shows.
    e.build({}, true);
    CHECK(e.hud.stats().organize_shown && e.filled(0) + e.filled(1) + e.filled(2) == 0 && e.hud.stats().fleet_slots == 0);
}

// legacy docs/re/UI.md §7.2: the local player's orbit: slot k -> pane k, whatever the provider order.
void test_slots_to_panes() {
    Env e;
    e.build({make_fleet(902, 2, false, 1), make_fleet(900, 0, false, 1), make_fleet(901, 1, false, 1)}, true);
    CHECK(e.icon(0, 0) == "i_900_0.tga" && e.icon(1, 0) == "i_901_0.tga" && e.icon(2, 0) == "i_902_0.tga");
    CHECK(e.header_shown(0) && e.header_shown(1) && e.header_shown(2) && e.hud.stats().fleet_slots == 3);
    CHECK(e.hud.draggable(e.id("q1_fleet")) && e.hud.draggable(e.id("q2_0001")) && e.hud.draggable(e.id("q3_0001")));
}

// legacy docs/re/UI.md §7.2: every own slot-0 fleet merges into pane 0, one pad run after the other from the first pad.
void test_slot0_merge() {
    Env e;
    e.build({make_fleet(900, 0, false, 2), make_fleet(901, 1, false, 1), make_fleet(902, 0, false, 1)}, true);
    CHECK(e.filled(0) == 3 && e.icon(0, 0) == "i_900_0.tga" && e.icon(0, 1) == "i_900_1.tga" && e.icon(0, 2) == "i_902_0.tga");
    CHECK(e.filled(1) == 1 && e.icon(1, 0) == "i_901_0.tga" && e.filled(2) == 0);
    // The header stands for the pane's first fleet: dragging it onto the other planet moves fleet 900.
    float sx = 0, sy = 0;
    CHECK(project(e.frame.view, e.planets[1].position, sx, sy));
    const Vec2f p = e.center_px("q1_fleet");
    std::vector<commands::EventData> out;
    RoutedInput r;
    const int32_t hc = e.id("q1_fleet");
    r.world.mouse_x = static_cast<int32_t>(p.x);
    r.world.mouse_y = static_cast<int32_t>(p.y);
    r.hover_component = hc;
    r.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
    r.hud = {{HudPointerEvent::Kind::Press, Button::Left, hc, r.world.mouse_x, r.world.mouse_y}};
    e.hud.update_input(r, false, false, 1.0, out);
    r.hud.clear();
    r.world.mouse_x = static_cast<int32_t>(sx);
    r.world.mouse_y = static_cast<int32_t>(sy);
    r.hover_component = -1;
    e.hud.update_input(r, false, false, 1.1, out);
    r.owner = {};
    r.hud = {{HudPointerEvent::Kind::Release, Button::Left, -1, r.world.mouse_x, r.world.mouse_y}};
    e.hud.update_input(r, false, false, 1.2, out);
    CHECK(out.size() == 1 && out[0] == commands::ev::move_object_to_object(900, 101));
}

// legacy docs/re/UI.md §7.2: a pane shows at most its pads; the rest of the stacks are not drawn.
void test_pane_overflow() {
    Env e;
    e.build({make_fleet(900, 0, false, 4)}, true);
    CHECK(e.filled(0) == kPad && e.hud.stats().fleet_slots == static_cast<uint32_t>(kPad));
}

// legacy docs/re/UI.md §7.2, second row: the orbit is not the local player's. Foreign fleets (merged) -> pane 0, own slot 1 -> pane 1,
// own slots 0 and 2 -> pane 2 (merged); foreign units are drawn but inert.
void test_foreign_orbit() {
    Env e;
    e.build({make_fleet(903, 2, false, 1), make_fleet(901, 1, false, 1), make_fleet(905, 1, true, 1), make_fleet(902, 0, false, 2),
             make_fleet(904, 0, true, 1)},
            false);
    CHECK(e.filled(0) == 2 && e.icon(0, 0) == "i_905_0.tga" && e.icon(0, 1) == "i_904_0.tga");  // both foreign fleets, feed order
    CHECK(e.filled(1) == 1 && e.icon(1, 0) == "i_901_0.tga");
    CHECK(e.filled(2) == kPad && e.icon(2, 0) == "i_903_0.tga" && e.icon(2, 1) == "i_902_0.tga" && e.icon(2, 2) == "i_902_1.tga");
    CHECK(e.header_shown(0) && e.header_shown(1) && e.header_shown(2));
    // Pane 0 is foreign: not draggable (header and pads), clicks do nothing; the own panes are draggable and click-selectable.
    CHECK(!e.hud.draggable(e.id("q1_fleet")) && !e.hud.draggable(e.id("q1_0001")) && !e.hud.draggable(e.id("q1_0002")));
    CHECK(e.hud.draggable(e.id("q2_fleet")) && e.hud.draggable(e.id("q2_0001")) && e.hud.draggable(e.id("q3_0001")));
    CHECK(e.click("q1_0001").empty() && e.click("q1_fleet").empty());
    const std::vector<HudAction> own = e.click("q2_0001");
    CHECK(own.size() == 1 && own[0].kind() == HudAction::Kind::GalacticSelect &&
          own[0].as<hud_act::GalacticSelect>()->ids == std::vector<uint32_t>{9011});
    // Dropping an own unit on a foreign pad merges nothing; on an own fleet's pad it merges (op 3).
    bool valid = true;
    CHECK(e.drag("q2_0001", "q1_0001", &valid).empty() && !valid);
    CHECK(e.drag("q2_0001", "q1_fleet", &valid).empty() && !valid);
    const std::vector<commands::EventData> o = e.drag("q2_0001", "q3_0001", &valid);
    CHECK(valid && o.size() == 1 && o[0] == fleet_management_event(commands::kFleetMerge, 903, 901, 9011));
    // A lone foreign fleet: pane 0 only, the other panes empty.
    e.build({make_fleet(906, 0, true, 1)}, false);
    CHECK(e.filled(0) == 1 && e.filled(1) == 0 && e.filled(2) == 0 && !e.hud.draggable(e.id("q1_0001")));
}

// [port] fleets without a slot, or on a taken pane, take the first empty pane (as the map's build_planet_stacks).
void test_unknown_slots() {
    Env e;
    e.build({make_fleet(900, -1, false, 1), make_fleet(901, 2, false, 1), make_fleet(902, -1, false, 1)}, true);
    CHECK(e.icon(2, 0) == "i_901_0.tga" && e.icon(0, 0) == "i_900_0.tga" && e.icon(1, 0) == "i_902_0.tga");
    // Two fleets claim slot 1: the second takes the first empty pane (0).
    e.build({make_fleet(900, 1, false, 1), make_fleet(901, 1, false, 1)}, true);
    CHECK(e.icon(1, 0) == "i_900_0.tga" && e.icon(0, 0) == "i_901_0.tga" && e.filled(2) == 0);
    // Foreign orbit: a slot-less own fleet takes the first empty pane (pane 0 holds no foreign fleet here).
    e.build({make_fleet(900, -1, false, 1), make_fleet(901, 1, false, 1)}, false);
    CHECK(e.icon(1, 0) == "i_901_0.tga" && e.icon(0, 0) == "i_900_0.tga" && e.filled(2) == 0);
    // legacy docs/re/UI.md §7.2 first row: in the local player's orbit a non-local (e.g. allied) fleet fills no pane, even a free one.
    e.build({make_fleet(904, 2, true, 1), make_fleet(901, 1, false, 1)}, true);
    CHECK(e.filled(0) == 0 && e.icon(1, 0) == "i_901_0.tga" && e.filled(2) == 0 && e.hud.stats().fleet_slots == 1);
    // More fleets than panes: the surplus is not shown.
    e.build({make_fleet(900, -1, false, 1), make_fleet(901, -1, false, 1), make_fleet(902, -1, false, 1), make_fleet(903, -1, false, 1)}, true);
    CHECK(e.filled(0) == 1 && e.filled(1) == 1 && e.filled(2) == 1 && e.hud.stats().fleet_slots == 3);
}

// legacy docs/re/UI.md §7.4: q{n}_0000 is the header pad, never a unit pad: units start at q{n}_0001. #515: it shows the
// pane's fleet lead, and a unit dropped on it becomes the lead (SetGUIIndex 999, drop 0x3d63f0).
void test_header_pad() {
    Env e;
    e.build({make_fleet(900, 0, false, 2)}, true);
    CHECK(!e.hidden("q1_0001") && !e.hidden("q1_0002") && e.hidden("q1_0003"));
    // No lead: the header pad shows in every pane, empty; it is no drag source and a click selects nothing.
    CHECK(!e.hidden("q1_0000") && !e.hidden("q2_0000") && !e.hidden("q3_0000") && e.icon(0, -1).empty());
    CHECK(!e.hud.draggable(e.id("q1_0000")) && e.click("q1_0000").empty());
    const auto set = [](uint32_t u, uint32_t index) { return commands::ev::set_gui_index(u, index); };
    bool valid = false;
    // A unit of the same pane: it becomes the lead (no merge, no lead to clear).
    std::vector<commands::EventData> o = e.drag("q1_0002", "q1_0000", &valid);
    CHECK(valid && o.size() == 1 && o[0] == set(9002, commands::kPathfinderGuiIndex));
    // From another pane: merged into the pad's fleet first, then made the lead.
    e.build({make_fleet(900, 0, false, 2), make_fleet(901, 1, false, 1)}, true);
    o = e.drag("q2_0001", "q1_0000", &valid);
    CHECK(valid && o.size() == 2 && o[0] == fleet_management_event(commands::kFleetMerge, 900, 901, 9011) &&
          o[1] == set(9011, commands::kPathfinderGuiIndex));

    // A lead: it shows on the header pad (icon, its own select) and leaves its stack; the header pad drags it like a unit pad.
    GalacticFleet f = make_fleet(900, 0, false, 3);
    f.units[1].lead = true;
    e.build({f, make_fleet(901, 1, false, 1)}, true);
    CHECK(e.icon(0, -1) == "i_900_1.tga" && e.filled(0) == 2 && e.icon(0, 0) == "i_900_0.tga" && e.icon(0, 1) == "i_900_2.tga");
    CHECK(e.hud.draggable(e.id("q1_0000")));
    std::vector<HudAction> a = e.click("q1_0000");
    CHECK(a.size() == 1 && a[0].as<hud_act::GalacticSelect>() && a[0].as<hud_act::GalacticSelect>()->ids == std::vector<uint32_t>{9002});
    // Another unit of the pane replaces it: the old lead is cleared first.
    o = e.drag("q1_0001", "q1_0000", &valid);
    CHECK(valid && o.size() == 2 && o[0] == set(9002, commands::kNoGuiIndex) && o[1] == set(9001, commands::kPathfinderGuiIndex));
    // The lead itself back on its pad does nothing; dragged onto another fleet's pad it merges as any unit.
    CHECK(e.drag("q1_0000", "q1_0000", &valid).empty() && !valid);
    o = e.drag("q1_0000", "q2_0001", &valid);
    CHECK(valid && o.size() == 1 && o[0] == fleet_management_event(commands::kFleetMerge, 901, 900, 9002));
    // Refused: a whole fleet (its header), a unit whose type may not lead, a foreign pane's pad, an empty pane's pad.
    CHECK(e.drag("q2_fleet", "q1_0000", &valid).empty() && !valid);
    GalacticFleet sw = make_fleet(901, 1, false, 1);
    sw.units[0].no_lead = true;
    e.build({f, sw}, true);
    CHECK(e.drag("q2_0001", "q1_0000", &valid).empty() && !valid);
    e.build({make_fleet(906, 0, true, 1), make_fleet(901, 1, false, 1)}, false);
    CHECK(e.drag("q2_0001", "q1_0000", &valid).empty() && !valid);
    CHECK(e.drag("q2_0001", "q3_0000", &valid).empty() && !valid);
}

// legacy docs/re/UI.md §7.2: units of one fleet with the same type share a pad with the count; other types and kNoSlotType units do not.
void test_stacks() {
    Env e;
    GalacticFleet f = make_fleet(900, 0, false, 0);
    auto unit = [&](uint32_t obj, const char* icon, uint32_t type) { f.units.push_back({obj, icon, 1, false, type}); };
    unit(9001, "i_900_0.tga", 7);
    unit(9002, "i_900_1.tga", 8);
    unit(9003, "i_900_0.tga", 7);
    unit(9004, "i_900_0.tga", 7);
    f.units.back().selected = true;  // any member highlights the shared pad
    unit(9005, "i_900_1.tga", kNoSlotType);
    unit(9006, "i_900_1.tga", kNoSlotType);
    e.build({f}, true);
    CHECK(e.filled(0) == 3 && e.icon(0, 0) == "i_900_0.tga" && e.icon(0, 1) == "i_900_1.tga" && e.icon(0, 2) == "i_900_1.tga");
    CHECK(e.hud.stats().fleet_slots == 3);
    auto text = [&](int pad) { return e.hud.buttons().find_state(static_cast<uint32_t>(e.id(e.pad_name(0, pad))))->text; };
    CHECK(text(0) == U"3" && text(1).empty() && text(2).empty());
    CHECK(e.frame_at("q1_0001", 0, 0.25f));
    CHECK(!e.frame_at("q1_0002", 0, 0.25f));
    // Clicking a stack selects all its members; dragging it takes its first unit only.
    const std::vector<HudAction> a = e.click("q1_0001");
    CHECK(a.size() == 1 && a[0].as<hud_act::GalacticSelect>() &&
          a[0].as<hud_act::GalacticSelect>()->ids == std::vector<uint32_t>({9001, 9003, 9004}));
    // Two fleets do not share stacks even with equal types (a drag names one fleet).
    GalacticFleet g = make_fleet(901, 0, false, 0);
    g.units.push_back({9101, "i_901_0.tga", 7, false, 7});
    e.build({f, g}, true);
    CHECK(e.filled(0) == kPad);  // 3 stacks of f fill the 3 pads; fleet 901's stack has no pad left
    bool valid = false;
    e.build({make_fleet(902, 1, false, 1), g}, true);
    const std::vector<commands::EventData> o = e.drag("q1_0001", "q2_0001", &valid);
    CHECK(valid && o.size() == 1 && o[0] == fleet_management_event(commands::kFleetMerge, 902, 901, 9101));
}

// The hover art has an alpha flag and the same dimensions as the portrait.
void test_hover_frame() {
    Env e;
    e.build({make_fleet(900, 0, false, 2)}, true);
    const auto count = [&](HudList list) { return e.hud.draw_list().items(0, list).size(); };
    const size_t icons = count(HudList::Alpha);
    std::vector<commands::EventData> out;
    for (const int32_t ci : {e.id("q1_0001"), e.id("q1_0002"), -1}) {
        RoutedInput r;
        r.hover_component = ci;
        e.hud.update_input(r, false, false, 1.0, out);
        e.hud.build(e.frame);
        CHECK(count(HudList::Alpha) == icons);
        CHECK(count(HudList::Additive) == (ci == -1 ? 0u : 1u));
    }
    // Moving off a selected unit leaves its frame over the portrait until deselection.
    GalacticFleet fleet = make_fleet(900, 0, false, 2);
    fleet.units.front().selected = true;
    e.build({fleet}, true);
    CHECK(count(HudList::Alpha) == icons && count(HudList::Additive) == 1);
    RoutedInput move;
    move.hover_component = e.id("q1_0002");
    e.hud.update_input(move, false, false, 1.1, out);
    e.hud.build(e.frame);
    CHECK(count(HudList::Alpha) == icons && e.frame_at("q1_0001", 0, 0.25f) && e.frame_at("q1_0002", 0, 0.0f));
    move.hover_component = -1;
    e.hud.update_input(move, false, false, 1.2, out);
    fleet.units.front().selected = false;
    e.build({fleet}, true);
    CHECK(count(HudList::Alpha) == icons && count(HudList::Additive) == 0);
}

// #1775: empty pads in the same fleet hold a stack's display position across a panel rebuild.
void test_reorder() {
    Env e;
    auto a = make_fleet(900, 0, false, 2);
    a.units.front().type = 17;
    a.units.push_back({9003, "i_900_0.tga", 1, false, 17});
    a.units.push_back({9004, "i_900_0.tga", 1, false, 17});
    a.units.back().lead = true;
    const auto b = make_fleet(901, 1, false, 1), c = make_fleet(902, 2, false, 1);
    e.build({a, b, c}, true);
    for (int pane = 0; pane < 3; ++pane) {
        bool valid = false;
        const auto out = e.drag(e.pad_name(pane, 0), e.pad_name(pane, 2), &valid);
        CHECK(valid && out.empty());
    }
    e.build({}, true);
    e.build({a, b, c}, true);
    CHECK(e.icon(0, 0).empty() && e.icon(0, 1) == "i_900_1.tga" && e.icon(0, 2) == "i_900_0.tga");
    CHECK(e.icon(1, 0).empty() && e.icon(1, 2) == "i_901_0.tga");
    CHECK(e.icon(2, 0).empty() && e.icon(2, 2) == "i_902_0.tga");
    CHECK(!e.hidden("q1_0000") && e.filled(0) == 2);
    alamo::ByteWriter saved;
    e.hud.write_fleet_order(saved);
    Env loaded;
    alamo::ByteReader r(saved.bytes());
    CHECK(loaded.hud.read_fleet_order(r) && r.done());
    a.units.erase(a.units.begin());  // one member transferred to another fleet
    loaded.build({a, b, c}, true);
    CHECK(loaded.icon(0, 0).empty() && loaded.icon(0, 2) == "i_900_0.tga");
    CHECK(loaded.icon(1, 2) == "i_901_0.tga" && loaded.icon(2, 2) == "i_902_0.tga");
    alamo::ByteReader truncated(std::span(saved.bytes()).first(saved.size() - 1));
    CHECK(!loaded.hud.read_fleet_order(truncated));
    alamo::ByteReader legacy({});
    CHECK(loaded.hud.read_fleet_order(legacy));
    loaded.build({a, b, c}, true);
    CHECK(loaded.icon(1, 0) == "i_901_0.tga");
    bool valid = true;
    CHECK(e.drag("q1_0003", "q1_0002", &valid).empty() && !valid);
    const auto acts = e.click("q1_0003");
    CHECK(acts.size() == 1 && acts[0].as<hud_act::GalacticSelect>() &&
          acts[0].as<hud_act::GalacticSelect>()->ids == std::vector<uint32_t>({9001, 9003}));
    const auto transfer = e.drag("q1_0003", "q2_0003", &valid);
    CHECK(valid && transfer.size() == 1 && transfer[0] == fleet_management_event(commands::kFleetMerge, 901, 900, 9001));
    // A lead returning to its old stack must not override a more recent move.
    auto regroup = make_fleet(900, 0, false, 2);
    regroup.units.front().type = 17;
    regroup.units.front().lead = true;
    regroup.units.push_back({9003, "i_900_0.tga", 1, false, 17});
    e.build({regroup, b, c}, true);
    CHECK(e.drag("q1_0003", "q1_0001", &valid).empty() && valid);
    regroup.units.front().lead = false;
    e.build({regroup, b, c}, true);
    CHECK(e.icon(0, 0) == "i_900_0.tga" && e.icon(0, 2).empty());
    // A deliberate transfer to an empty pad in a different fleet retains the target position.
    CHECK(e.drag("q1_0001", "q2_0002", &valid).size() == 1 && valid);
    auto received = b;
    received.units.push_back(regroup.units.front());
    regroup.units.erase(regroup.units.begin());
    e.build({regroup, received, c}, true);
    CHECK(e.icon(1, 0).empty() && e.icon(1, 1) == "i_900_0.tga" && e.icon(1, 2) == "i_901_0.tga");
    // A pending or rejected merge keeps the source in its chosen position.
    CHECK(e.drag("q3_0003", "q2_0001", &valid).size() == 1 && valid);
    CHECK(e.icon(2, 0).empty() && e.icon(2, 2) == "i_902_0.tga");
    // A singleton can fall back to a free neighbour without displacing the occupied target.
    Env single;
    single.build({make_fleet(900, 0, false, 2)}, true);
    CHECK(single.drag("q1_0002", "q1_0003", &valid).empty() && valid);
    CHECK(single.drag("q1_0003", "q1_0001", &valid).empty() && valid);
    CHECK(single.icon(0, 0) == "i_900_0.tga" && single.icon(0, 1) == "i_900_1.tga" && single.icon(0, 2).empty());
}

// legacy docs/re/UI.md §7.3: a drop on an empty pane makes a new fleet, on a pad of an occupied pane it merges.
void test_empty_pads() {
    Env e;
    e.build({make_fleet(900, 0, false, 2), make_fleet(901, 1, false, 1)}, true);
    CHECK(e.hidden("q1_0003") && e.hidden("q2_0002") && e.hidden("q3_0001"));
    // Drag unit 9011 (fleet 901, pane 1) onto the empty pane 2: detach into a new fleet in slot 2.
    bool valid = false;
    std::vector<commands::EventData> o = e.drag("q2_0001", "q3_0001", &valid);
    commands::EventData want = fleet_management_event(commands::kFleetDetach, 100, 901, 9011);
    want.set("b", 2u);
    CHECK(valid && o.size() == 1 && o[0] == want);
    // The empty pads are gone again after the drop.
    CHECK(e.hidden("q3_0001") && e.hidden("q1_0003"));
    // A different fleet merges. Inside the source pane only the display position changes.
    o = e.drag("q2_0001", "q1_0003", &valid);
    CHECK(valid && o.size() == 1 && o[0] == fleet_management_event(commands::kFleetMerge, 900, 901, 9011));
    o = e.drag("q1_0001", "q1_0003", &valid);
    CHECK(valid && o.empty());
    CHECK(e.hidden("q1_0001") && e.icon(0, 1) == "i_900_1.tga" && e.icon(0, 2) == "i_900_0.tga");
    // The whole fleet (its header) dropped on an empty pane changes its slot (op 8).
    o = e.drag("q2_fleet", "q3_0002", &valid);
    CHECK(valid && o.size() == 1 && o[0] == fleet_management_event(commands::kFleetSlot, 100, 901, commands::kNoObject, commands::kNoObject, 2));
    // A foreign pane is no target (its empty pads stay hidden during a drag, #1151: test_empty_pads_foreign_orbit).
    e.build({make_fleet(906, 0, true, 1), make_fleet(901, 1, false, 1)}, false);
    o = e.drag("q2_0001", "q1_0001", &valid);
    CHECK(!valid && o.empty());
}

// #1151 (0x3e1ca0, 0x3e29e3 [H]): during a drag in the foreign-orbit layout pane 0 (q1, the other players' fleets) keeps its
// empty pads hidden; panes 1 and 2 show theirs as drop targets. The own-orbit layout shows them on all three panes.
void test_empty_pads_foreign_orbit() {
    for (const bool local : {false, true}) {
        Env e;
        const std::vector<GalacticFleet> fleets = local ? std::vector<GalacticFleet>{make_fleet(900, 0, false, 1), make_fleet(901, 1, false, 1)}
                                                        : std::vector<GalacticFleet>{make_fleet(906, 0, true, 1), make_fleet(901, 1, false, 1)};
        e.build(fleets, local);
        CHECK(!e.hidden("q1_0001") && e.hidden("q1_0002") && e.hidden("q2_0002") && e.hidden("q3_0001"));
        // Hold a drag of fleet 901's unit (pane 1).
        const int32_t fc = e.id("q2_0001");
        const Vec2f p = e.center_px("q2_0001");
        CHECK(p.x >= 0);
        std::vector<commands::EventData> out;
        RoutedInput r;
        r.world.mouse_x = static_cast<int32_t>(p.x);
        r.world.mouse_y = static_cast<int32_t>(p.y);
        r.hover_component = fc;
        r.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
        r.hud = {{HudPointerEvent::Kind::Press, Button::Left, fc, r.world.mouse_x, r.world.mouse_y}};
        e.hud.update_input(r, false, false, 1.0, out);
        r.hud.clear();
        r.world.mouse_x += 10;
        e.hud.update_input(r, false, false, 1.05, out);
        CHECK(e.hud.drag().active);
        e.build(fleets, local);
        CHECK(!e.hidden("q1_0001"));                      // the filled pad stays
        CHECK(e.hidden("q1_0002") == !local);             // pane 0's empty pads: only in the own-orbit layout
        CHECK(e.hud.buttons().find_state(static_cast<uint32_t>(e.id("q3_0003")))->no_blank);
        CHECK(!e.hud.buttons().find_state(static_cast<uint32_t>(e.id("q3_0000")))->no_blank);  // pathfinder
        CHECK(e.hidden("q1_0003") == !local);
        CHECK(!e.hidden("q2_0002") && !e.hidden("q3_0001") && !e.hidden("q3_0003"));  // panes 1 and 2: always while dragging
    }
}

// #1151 (0x3e85e5..0x3e86e8 [H]): the own-orbit layout needs no visible foreign fleet and the local player as orbit controller.
void test_orbit_local_rule() {
    CHECK(galactic_orbit_local(0, 0, false));
    CHECK(!galactic_orbit_local(0, 0, true));   // a visible foreign (or allied, or non-blockading) fleet in orbit
    CHECK(!galactic_orbit_local(0, 1, false));  // another player's starbase, or another player's fleet first in orbit
    CHECK(!galactic_orbit_local(0, -1, false)); // nothing controls the orbit (0x3f9270 returns no player)
    CHECK(!galactic_orbit_local(-1, -1, false));
}

// The organiser feeds nothing while it is closed.
void test_closed() {
    Env e;
    e.frame.organize_open = false;
    e.build({make_fleet(900, 0, false, 1)}, true);
    CHECK(!e.hud.stats().organize_shown && e.hud.stats().fleet_slots == 0 && e.filled(0) == 0);
}

// #515: with the organiser closed (the galaxy view) no pane pad shows or takes a hit, during a drag included: neither the
// header pads q{n}_0000, nor the empty drop-target pads of legacy docs/re/UI.md §7.3, nor the fleet headers.
void test_closed_while_dragging() {
    Env e;
    e.build({make_fleet(900, 0, false, 1)}, true);
    // Start a drag of fleet 900's unit pad, then close the organiser while the drag is still held.
    const int32_t fc = e.id("q1_0001");
    const Vec2f p = e.center_px("q1_0001");
    CHECK(p.x >= 0);
    std::vector<commands::EventData> out;
    RoutedInput r;
    r.world.mouse_x = static_cast<int32_t>(p.x);
    r.world.mouse_y = static_cast<int32_t>(p.y);
    r.hover_component = fc;
    r.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
    r.hud = {{HudPointerEvent::Kind::Press, Button::Left, fc, r.world.mouse_x, r.world.mouse_y}};
    e.hud.update_input(r, false, false, 1.0, out);
    r.hud.clear();
    r.world.mouse_x += 10;
    e.hud.update_input(r, false, false, 1.05, out);
    CHECK(e.hud.drag().active);
    e.build({make_fleet(900, 0, false, 1)}, true);
    CHECK(!e.hidden("q3_0003"));  // open organiser: the empty pads show as drop targets
    e.frame.organize_open = false;
    e.build({make_fleet(900, 0, false, 1)}, true);
    CHECK(e.hud.drag().active && !e.hud.stats().organize_shown && e.hud.stats().fleet_slots == 0);
    for (int n = 1; n <= 3; ++n) {
        const std::string q = "q" + std::to_string(n) + "_";
        CHECK(e.hidden(q + "fleet"));
        for (int c = 0; c <= kPad; ++c) {
            const std::string name = q + "000" + std::to_string(c);
            CHECK(e.hidden(name));
            CHECK(e.center_px(name).x < 0);  // no hit box
        }
    }
    // A new campaign can reuse the same component for a different fleet while the button is held.
    e.hud.cancel_drag();
    e.frame.organize_open = true;
    e.build({make_fleet(901, 0, false, 1)}, true);
    r.world.mouse_x += 10;
    e.hud.update_input(r, false, false, 1.1, out);
    CHECK(!e.hud.drag().active);
    r.owner = {};
    r.hud = {{HudPointerEvent::Kind::Release, Button::Left, -1, r.world.mouse_x, r.world.mouse_y}};
    e.hud.update_input(r, false, false, 1.2, out);
    CHECK(out.empty());
}

// #75 t06 (retail shell bones): the fleet header sits on its pane's tab right of the "Fleet n" label, scaled to the tab,
// not on its off-screen bone; icon_fleet0{n} shows only a stealth / raid fleet's marker; Slot_00 and space_Pad_1 / _02
// never draw, during a drag included.
void test_tab_header() {
    Env e(true);
    const auto box = [&](const std::string& name, HudHitBox& out) {
        const int32_t c = e.id(name);
        for (const HudHitBox& h : e.hud.hit_boxes())
            if (h.component == c) {
                out = h;
                return true;
            }
        return false;
    };
    GalacticFleet f = make_fleet(900, 1, false, 2);
    f.emblem = 0;
    e.build({f}, true);
    const ComponentPlacement& label = e.hud.layout().placement(static_cast<uint32_t>(e.id("text_fleet2")));
    CHECK(label.placed && label.from_bone);
    HudHitBox h;
    CHECK(box("q2_fleet", h));
    const float cy = 0.5f * (h.min.y + h.max.y);
    CHECK(h.min.x > label.center.x && std::fabs(cy - label.center.y) < 0.5f);  // right of the label start, on its line
    CHECK(std::fabs((h.max.y - h.min.y) - 22.0f) < 0.5f);                    // the tab's height
    const Vec2f px = e.center_px("q2_fleet");
    CHECK(px.x >= 0 && px.x < 1024 && px.y >= 0 && px.y < 768);  // on screen (the bone is not)
    CHECK(e.hud.draggable(e.id("q2_fleet")));
    // No stealth / raid: no marker; the panes without a fleet have no header either.
    CHECK(e.hidden("icon_fleet02") && !box("icon_fleet02", h) && e.hidden("q1_fleet") && e.hidden("icon_fleet01"));
    f.stealth = true;
    e.build({f}, true);
    const ButtonRuntime* r = e.hud.buttons().find_state(static_cast<uint32_t>(e.id("icon_fleet02")));
    CHECK(r && !r->hidden && r->alt == 0 && r->tooltip_index == 0 && box("icon_fleet02", h));
    f.stealth = false;
    f.raid = true;
    e.build({f}, true);
    r = e.hud.buttons().find_state(static_cast<uint32_t>(e.id("icon_fleet02")));
    CHECK(r && !r->hidden && r->alt == 1 && r->tooltip_index == 1);
    // The undriven components: no hit box (nothing drawn), before and during a drag.
    const auto none = [&] { return !box("Slot_00", h) && !box("space_Pad_1", h) && !box("space_Pad_02", h); };
    CHECK(none());
    e.build({make_fleet(900, 1, false, 2)}, true);
    const Vec2f p = e.center_px("q2_0001");
    std::vector<commands::EventData> out;
    RoutedInput ri;
    ri.world.mouse_x = static_cast<int32_t>(p.x);
    ri.world.mouse_y = static_cast<int32_t>(p.y);
    ri.hover_component = e.id("q2_0001");
    ri.owner[static_cast<size_t>(Button::Left)] = PointerTarget::Hud;
    ri.hud = {{HudPointerEvent::Kind::Press, Button::Left, ri.hover_component, ri.world.mouse_x, ri.world.mouse_y}};
    e.hud.update_input(ri, false, false, 1.0, out);
    ri.hud.clear();
    ri.world.mouse_x += 10;
    e.hud.update_input(ri, false, false, 1.05, out);
    CHECK(e.hud.drag().active);
    e.hud.build(e.frame);
    CHECK(none() && !e.hidden("q3_0001"));  // the empty pads show as drop targets; the undriven components do not
}

}  // namespace

namespace {

// [port: Gabriel, 2026-11-13] fleet / ship names: the header's and a unit pad's tooltip text; a named unit is not merged
// into its type's stack; a double click on an own pad asks for a rename (HudAction::Rename), a foreign pad does not.
void test_names() {
    Env e;
    GalacticFleet f = make_fleet(900, 1, false, 3);
    for (GalacticFleetSlot& u : f.units) u.type = 7;  // one type: an unnamed fleet would be a single stack of 3
    f.name = U"Home Fleet";
    f.emblem = 0;
    f.units[1].name = U"Avenger";
    e.build({f}, true);
    const auto state = [&](const std::string& n) { return e.hud.buttons().find_state(static_cast<uint32_t>(e.id(n))); };
    CHECK(state("q2_fleet") && state("q2_fleet")->tooltip_text == U"Home Fleet");
    CHECK(state("q2_fleet") && state("q2_fleet")->icon_override == "i_emblem.tga");
    CHECK(e.filled(1) == 2);  // the stack of the two unnamed units, then the named one on its own pad
    CHECK(state(Env::pad_name(1, 0))->text == U"2" && state(Env::pad_name(1, 0))->tooltip_text.empty());
    CHECK(state(Env::pad_name(1, 1))->text.empty() && state(Env::pad_name(1, 1))->tooltip_text == U"Avenger");
    CHECK(e.icon(1, 1) == "i_900_1.tga");

    const auto renames = [](const std::vector<HudAction>& acts) {
        std::vector<HudAction> out;
        for (const HudAction& a : acts)
            if (a.kind() == HudAction::Kind::Rename) out.push_back(a);
        return out;
    };
    // A double click on the named unit's pad: one Rename for that unit (not the fleet), after the usual select.
    CHECK(renames(e.click(Env::pad_name(1, 1), 3.0)).empty());
    std::vector<HudAction> r = renames(e.click(Env::pad_name(1, 1), 3.3));
    CHECK(r.size() == 1 && r[0].as<hud_act::Rename>()->object == 9002 && !r[0].as<hud_act::Rename>()->fleet);
    CHECK(renames(e.click(Env::pad_name(1, 1), 3.5)).empty());  // a third click starts over
    // The header: the fleet. Too slow a second click is no double click.
    CHECK(renames(e.click("q2_fleet", 5.0)).empty());
    CHECK(renames(e.click("q2_fleet", 5.7)).empty());
    r = renames(e.click("q2_fleet", 5.9));
    CHECK(r.size() == 1 && r[0].as<hud_act::Rename>()->object == 900 && r[0].as<hud_act::Rename>()->fleet);
    // Two different pads are no double click.
    CHECK(renames(e.click(Env::pad_name(1, 0), 7.0)).empty());
    CHECK(renames(e.click(Env::pad_name(1, 1), 7.1)).empty());

    // A foreign fleet's pads are inert: no rename.
    Env g;
    GalacticFleet x = make_fleet(901, 0, true, 1);
    x.name = U"Pirates";
    g.build({x}, false);
    CHECK(renames(g.click(Env::pad_name(0, 0), 1.0)).empty() && renames(g.click(Env::pad_name(0, 0), 1.1)).empty());
}

// [port] the rename prompt: typing, the 32-character cap, Backspace, Enter / Esc, UTF-8 out, drawing only while open.
void test_rename_prompt() {
    using R = RenamePrompt::Result;
    RenamePrompt p;
    CHECK(!p.active() && p.update(U"x", false, true, false) == R::None);
    p.open(9002, false, "Avenger");
    CHECK(p.active() && p.object() == 9002 && !p.fleet() && p.text() == U"Avenger");
    CHECK(p.update(U"", true, false, false) == R::None && p.text() == U"Avenge");
    CHECK(p.update(U"r É", false, false, false) == R::None && p.text() == U"Avenger É");
    CHECK(p.utf8() == std::string("Avenger \xC3\x89"));
    CHECK(p.update(U"\x01", false, false, false) == R::None && p.text() == U"Avenger É");  // controls dropped
    CHECK(p.update(U"", false, true, false) == R::Submit && !p.active());
    p.open(900, true, "");
    CHECK(p.fleet() && p.text().empty());
    CHECK(p.update(std::u32string(40, U'a'), false, false, false) == R::None && p.text().size() == commands::kMaxObjectNameChars);
    CHECK(p.update(U"", false, false, true) == R::Cancel && !p.active());
    // Drawn only while open.
    std::unique_ptr<GlyphRasterizer> raster = make_box_rasterizer();
    FontCache fonts{*raster};
    HudCanvas canvas;
    resize_canvas(canvas, &fonts, 1024, 768);
    HudDrawList closed, open;
    p.build(closed, fonts, canvas, 0.0);
    p.open(900, true, "Home Fleet");
    p.build(open, fonts, canvas, 0.0);
    CHECK(closed.total() == 0 && open.total() > 0);
    // #176: a fleet group's prompt keeps the name within kFleetGroupNameMax UTF-8 bytes (whole characters only).
    p.open_fleet_group(7, "Vanguard");
    CHECK(p.active() && p.fleet_group() && !p.fleet() && p.object() == 7 && p.text() == U"Vanguard");
    CHECK(p.update(U"", false, false, true) == R::Cancel && !p.active());
    p.open_fleet_group(7, "");
    CHECK(p.update(std::u32string(40, U'\u00C9'), false, false, false) == R::None && p.text().size() == 16 &&
          p.utf8().size() == commands::kFleetGroupNameMax);
    CHECK(p.update(U"", false, true, false) == R::Submit && !p.active());
    p.open(900, true, "Home Fleet");
    CHECK(!p.fleet_group() && p.fleet());
}

}  // namespace

ALAMO_TEST_MAIN("alamo_ui_organizer_tests") {
    test_one_fleet();
    test_named_drops();
    test_redraw_during_press();
    test_garrison();
    test_hover_frame();
    test_names();
    test_rename_prompt();
    test_slots_to_panes();
    test_slot0_merge();
    test_pane_overflow();
    test_foreign_orbit();
    test_unknown_slots();
    test_header_pad();
    test_stacks();
    test_empty_pads();
    test_reorder();
    test_empty_pads_foreign_orbit();
    test_orbit_local_rule();
    test_closed();
    test_closed_while_dragging();
    test_tab_header();
    if (g_fail) {
        std::printf("alamo_ui_organizer_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_ui_organizer_tests: all passed\n");
    return 0;
}
