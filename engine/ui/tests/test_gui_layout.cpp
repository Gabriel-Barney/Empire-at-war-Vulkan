// alamo_ui_dialog_layout_tests (CPU, #2254): the sizes a dialog's controls take from the skin and the font
// (docs/re/DIALOG_LAYOUT.md), one test per rule, at 4:3 and at 16:9.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "alamo/data/xml.hpp"
#include "alamo/ui/gui_dialog.hpp"
#include "alamo/ui/gui_resource.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using namespace alamo::ui;

using ::alamo::test::g_fail;

namespace {

const char* kRc = R"RC(
IDD_LAYOUT_DIALOG DIALOGEX 0, 0, 900, 700
STYLE DS_SETFONT | WS_POPUP
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    LISTBOX         IDC_LIST,20,20,300,200,LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    LISTBOX         IDC_PLAIN_LIST,20,400,300,200,LBS_NOINTEGRALHEIGHT | WS_TABSTOP
    COMBOBOX        IDC_COMBO,400,20,200,160,CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP
    PUSHBUTTON      "Start",IDC_START,400,300,120,24
    PUSHBUTTON      "",IDC_LOGO,400,400,118,118
    PUSHBUTTON      "",IDC_WIDE_LOGO,400,520,160,35
    PUSHBUTTON      "",IDC_HIDDEN_LOGO,560,400,118,118,NOT WS_VISIBLE
    PUSHBUTTON      "",IDC_HIGH_CAP,560,300,60,24
    CONTROL         "Custom2",IDC_IMAGE,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,650,20,200,150
    CONTROL         "",IDC_STRIP,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,650,300,25,25
    CONTROL         "",IDC_BAR,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,650,340,206,25
    CONTROL         "Radio",IDC_RADIO,"Button",BS_AUTORADIOBUTTON,650,400,120,10
    LTEXT           "One\nTwo\nThree",IDC_LINES,650,500,200,150
    LTEXT           "One\nTwo\nThree",IDC_LINES_OUTLINED,400,560,200,130
    CONTROL         "",IDC_NO_ART,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,650,370,206,25
END
)RC";

const char* kSkinXml = R"(<GUIDialogs><Textures File="MT_CommandBar">
  <Default>
    <Small_Frame_Left>left.tga</Small_Frame_Left><Small_Frame_Right>right.tga</Small_Frame_Right>
    <Small_Frame_Top>top.tga</Small_Frame_Top><Small_Frame_Bottom>bottom.tga</Small_Frame_Bottom>
    <Scroll_Up_Button>scroll.tga</Scroll_Up_Button><Combo_Box_Popdown_Button>arrow.tga</Combo_Box_Popdown_Button>
    <Button_Left>cap.tga</Button_Left><Button_Middle>middle.tga</Button_Middle><Button_Right>cap.tga</Button_Right>
    <Radio_On>dot_on.tga</Radio_On><Radio_Off>dot.tga</Radio_Off>
    <Frame_Left>frame_left.tga</Frame_Left><Frame_Right>frame_right.tga</Frame_Right>
    <Frame_Top>frame_top.tga</Frame_Top><Frame_Bottom>frame_bottom.tga</Frame_Bottom>
    <Frame_Top_Left>corner.tga</Frame_Top_Left><Frame_Background>back.tga</Frame_Background>
  </Default>
  <IDC_LOGO><Button_Left>none</Button_Left><Button_Middle>logo.tga</Button_Middle><Button_Right>none</Button_Right></IDC_LOGO>
  <IDC_WIDE_LOGO><Button_Left>none</Button_Left><Button_Middle>wide_logo.tga</Button_Middle><Button_Right>none</Button_Right></IDC_WIDE_LOGO>
  <IDC_HIDDEN_LOGO><Button_Left>none</Button_Left><Button_Middle>hidden_logo.tga</Button_Middle><Button_Right>none</Button_Right></IDC_HIDDEN_LOGO>
  <IDC_HIGH_CAP><Button_Left>none</Button_Left><Button_Right>high.tga</Button_Right><Button_Middle>scroll.tga</Button_Middle></IDC_HIGH_CAP>
  <IDC_STRIP><Radio_On>strip_on.tga</Radio_On><Radio_Off>strip.tga</Radio_Off></IDC_STRIP>
  <IDC_BAR><Radio_On>strip_on.tga</Radio_On><Radio_Off>strip.tga</Radio_Off></IDC_BAR>
  <IDC_BAR><Radio_Off>dot.tga</Radio_Off></IDC_BAR>
  <IDC_NO_ART><Radio_On>missing.tga</Radio_On></IDC_NO_ART>
</Textures><Fonts>
  <Default><Global_Default><Name>Arial</Name><Size>8</Size></Global_Default></Default>
  <IDC_LINES_OUTLINED><Name>Arial</Name><Size>8</Size><Outline>Yes</Outline></IDC_LINES_OUTLINED>
  <IDC_TITLE><Name>First</Name><Size>12</Size></IDC_TITLE>
  <IDC_TITLE><Name>Second</Name><Size>14</Size></IDC_TITLE>
</Fonts></GUIDialogs>)";

bool near(float a, float b, float tol = 0.02f) { return std::fabs(a - b) < tol; }

void populate_atlas(TextureAtlas& atlas) {
    atlas.texture_width = atlas.texture_height = 256;
    int32_t x = 0;
    const auto add = [&](const char* name, int32_t w, int32_t h) {
        atlas.add({name, static_cast<uint32_t>(x % 200), static_cast<uint32_t>(x / 200 * 40), static_cast<uint32_t>(w), static_cast<uint32_t>(h), true});
        x += 40;
    };
    add("left.tga", 2, 18);
    add("right.tga", 2, 18);
    add("top.tga", 18, 2);
    add("bottom.tga", 18, 3);
    add("scroll.tga", 26, 25);
    add("arrow.tga", 22, 25);
    add("cap.tga", 32, 32);
    add("middle.tga", 32, 32);
    add("dot_on.tga", 23, 23);
    add("dot.tga", 23, 23);
    const auto piece = [&](const char* name, uint32_t u, uint32_t w, uint32_t h) { atlas.add({name, u, 120, w, h, true}); };
    piece("frame_left.tga", 0, 12, 6);
    piece("frame_right.tga", 20, 14, 6);
    piece("frame_top.tga", 40, 6, 16);
    piece("frame_bottom.tga", 60, 6, 18);
    piece("corner.tga", 80, 40, 30);
    piece("back.tga", 130, 8, 8);
    atlas.add({"high.tga", 180, 200, 32, 40, true});
    atlas.add({"strip_on.tga", 0, 200, 175, 23, true});
    atlas.add({"strip.tga", 0, 230, 175, 23, true});
}

struct Fixture {
    DialogScript script;
    GuiSkin skin;
    TextureAtlas atlas;
    std::unique_ptr<GlyphRasterizer> raster = make_box_rasterizer();
    FontCache fonts{*raster};
    GuiManager gui;
    GuiDialog* d = nullptr;
    float k = 1.0f;  // the dialog's sideways stretch
    int hidden_resolves = 0;

    Fixture(uint32_t width, uint32_t height) {
        std::string err;
        CHECK(script.parse(kRc, &err));
        CHECK(skin.parse(data::XmlDocument::parse(std::string_view(kSkinXml), "GUIDialogs.xml").root()));
        populate_atlas(atlas);
        gui.init(script, skin, atlas, fonts);
        gui.set_image_resolver([this](std::string_view name) {
            if (name == "hidden_logo.tga") ++hidden_resolves;
            GuiImage i;
            if (name == "logo.tga" || name == "map.tga" || name == "hidden_logo.tga") {
                i.valid = true;
                i.page = kHudPageImageBase;
                i.size = {118, 118};
            } else if (name == "wide_logo.tga") {
                i.valid = true;
                i.page = kHudPageImageBase + 1;
                i.size = {320, 70};
            }
            return i;
        });
        gui.resize(width, height);
        d = gui.open("IDD_LAYOUT_DIALOG");
        CHECK(d != nullptr);
        k = d->stretch_x();
    }
    size_t at(std::string_view id) const { return static_cast<size_t>(d->find(id)); }
    GuiRect rect(std::string_view id) const { return d->control_rect(at(id)); }
    std::vector<HudQuad> quads(HudList list) {
        HudDrawList dl;
        gui.build(dl, 0.0);
        const auto items = dl.items(0, list);
        return {items.begin(), items.end()};
    }
    // The rectangles drawn with an atlas texture.
    std::vector<GuiRect> drawn(std::string_view texture) {
        std::vector<GuiRect> out;
        const GuiImage i = gui.image(texture);
        for (const HudQuad& q : quads(HudList::Alpha))
            if (q.page == i.page && q.uv0 == i.uv0) out.push_back({q.min, q.max});
        return out;
    }
    float unit_x() const { return gui.canvas().units_per_pixel_x; }
    float line(std::string_view id) const {
        return static_cast<float>(fonts.metrics(gui.control_font(*d, at(id))).line_height) * gui.canvas().units_per_pixel_y;
    }
};

// 0x1e07a0: the frame stands outside the dialog by the size of its edge pieces; the background ends at the dialog.
void test_dialog_frame(uint32_t w, uint32_t h) {
    Fixture f(w, h);
    const GuiRect d = f.d->rect();
    const auto one = [&](const char* texture) {
        const std::vector<GuiRect> r = f.drawn(texture);
        CHECK(r.size() == 1);
        return r.empty() ? GuiRect{} : r[0];
    };
    const GuiRect back = one("back.tga"), corner = one("corner.tga"), left = one("frame_left.tga"), right = one("frame_right.tga"),
                  top = one("frame_top.tga"), bottom = one("frame_bottom.tga");
    CHECK(near(back.min.x, d.min.x) && near(back.max.x, d.max.x) && near(back.min.y, d.min.y) && near(back.max.y, d.max.y));
    CHECK(near(left.max.x, d.min.x) && near(left.width(), 12.0f * f.k));
    CHECK(near(right.min.x, d.max.x) && near(right.width(), 14.0f * f.k));
    CHECK(near(top.min.y, d.max.y) && near(top.height(), 16.0f));
    CHECK(near(bottom.max.y, d.min.y) && near(bottom.height(), 18.0f));
    CHECK(near(corner.min.x, left.min.x) && near(corner.max.y, top.max.y) && near(corner.width(), 40.0f * f.k) && near(corner.height(), 30.0f));
    CHECK(near(top.min.x, corner.max.x) && near(left.max.y, corner.min.y));  // the edges fill the space between the corners
}

// 0x1cfca0, 0x1d02a0: rows stand two borders inside the frame, the box is cut to whole rows and the scroll bar takes its
// width from the list, with or without WS_VSCROLL.
void test_list_layout(uint32_t w, uint32_t h) {
    Fixture f(w, h);
    for (const char* id : {"IDC_LIST", "IDC_PLAIN_LIST"}) {
        const RcControl& rc = *(*f.d)[f.at(id)].def;
        f.d->set_items(id, std::vector<std::u32string>(60, U"X"));
        const GuiManager::ListLayout list = f.gui.list_layout(*f.d, f.at(id));
        const float line = f.line(id);
        const float rows = std::floor((200.0f - 8.0f + 1e-3f) / line);
        CHECK(near(f.rect(id).height(), rows * line + 8.0f));
        CHECK(near(f.rect(id).max.y, f.d->origin().y - static_cast<float>(rc.y)));
        CHECK(near(list.frame.width(), (300.0f - 26.0f) * f.k));
        CHECK(near(list.row(0).min.x, list.frame.min.x + 4.0f * f.k) && near(list.row(0).max.y, list.frame.max.y - 4.0f));
        CHECK(near(list.row(3).height(), line) && near(list.row(3).max.y, list.row(2).min.y));
        CHECK(near(list.highlight(0).min.x, list.frame.min.x + 2.0f * f.k) && near(list.highlight(0).max.x, list.frame.max.x - 2.0f * f.k));
        const GuiManager::ScrollBar bar = f.gui.scroll_bar(*f.d, f.at(id));
        CHECK(bar.active && bar.vis == static_cast<int32_t>(rows));
        CHECK(near(bar.col.width(), 26.0f * f.k) && near(bar.col.min.x, list.frame.max.x - 2.0f * f.k));
        // the row's text starts after a gap of 3
        const int32_t font = f.gui.control_font(*f.d, f.at(id));
        const float bearing = static_cast<float>(f.fonts.glyph(font, U'X')->origin_x) * f.unit_x();
        const std::vector<HudQuad> text = f.quads(HudList::Text);
        CHECK(std::any_of(text.begin(), text.end(), [&](const HudQuad& q) {
            return near(q.min.x - bearing, list.row(0).min.x + 3.0f * f.k, f.unit_x()) && list.row(0).contains({q.min.x, 0.5f * (q.min.y + q.max.y)});
        }));
        Vec2f point;
        CHECK(f.gui.list_row_point(*f.d, id, 2, point) && list.row_at(point.y) == 2);
    }
}

// 0x1e7b30, 0x1e8f60: the arrow keeps its texture's shape on the 1024 x 768 screen; the drop-down is a list as wide as the
// field, its scroll bar outside.
void test_combo_layout(uint32_t w, uint32_t h) {
    Fixture f(w, h);
    f.d->set_items("IDC_COMBO", std::vector<std::u32string>(40, U"X"), 0);
    const GuiRect field = f.rect("IDC_COMBO");
    const std::vector<GuiRect> arrow = f.drawn("arrow.tga");
    CHECK(arrow.size() == 1 && near(arrow[0].width(), 22.0f * f.k) && near(arrow[0].height(), 25.0f) && near(arrow[0].max.x, field.max.x));
    const GuiManager::ListLayout list = f.gui.list_layout(*f.d, f.at("IDC_COMBO"));
    const float line = f.line("IDC_COMBO");
    CHECK(near(list.frame.width(), field.width()) && near(list.frame.max.y, field.max.y - 25.0f));
    CHECK(near(list.frame.height(), std::floor((160.0f - 25.0f - 8.0f) / line) * line + 8.0f));
    const GuiRect bar = f.gui.scroll_bar(*f.d, f.at("IDC_COMBO")).col;
    CHECK(near(bar.min.x, field.max.x - 2.0f * f.k));
    // The wheel over the bar scrolls the open drop-down, outside the field's width too.
    f.d->get("IDC_COMBO")->open = true;
    const Vec2f px = f.gui.canvas().canvas_to_pixel(bar.max.x - 2.0f, 0.5f * (bar.min.y + bar.max.y));
    InputFrame in;
    in.width = w;
    in.height = h;
    in.mouse_x = static_cast<int32_t>(px.x);
    in.mouse_y = static_cast<int32_t>(px.y);
    in.mouse_inside = true;
    in.wheel = -1.0f;
    CHECK(f.gui.hit(in.mouse_x, in.mouse_y));
    RoutedInput routed;
    routed.wheel_target = PointerTarget::Dialog;
    std::vector<GuiEvent> events;
    f.gui.update(in, routed, 1.0, events);
    CHECK(f.d->get("IDC_COMBO")->top == 3);
}

// 0x1eec40: the middle texture's height is the button's; a texture outside the atlas gives both sizes.
void test_button_size(uint32_t w, uint32_t h) {
    Fixture f(w, h);
    const GuiRect start = f.rect("IDC_START"), logo = f.rect("IDC_LOGO"), wide = f.rect("IDC_WIDE_LOGO");
    CHECK(near(start.width(), 120.0f * f.k) && near(start.height(), 32.0f) && near(start.max.y, f.d->origin().y - 300.0f));
    CHECK(near(logo.width(), 128.0f * f.k) && near(logo.height(), 128.0f));
    CHECK(near(wide.width(), 512.0f * f.k) && near(wide.height(), 128.0f));
    std::vector<GuiRect> caps = f.drawn("cap.tga");
    std::erase_if(caps, [&](const GuiRect& q) { return !near(q.max.y, start.max.y); });
    CHECK(caps.size() == 2 && near(caps[0].width(), 32.0f * f.k) && near(caps[0].height(), 32.0f));
    const GuiRect short_button = f.rect("IDC_HIGH_CAP");  // an end piece higher than the middle hangs from the same top
    const std::vector<GuiRect> cap = f.drawn("high.tga");
    CHECK(near(short_button.height(), 25.0f) && cap.size() == 1 && near(cap[0].height(), 40.0f) && near(cap[0].width(), 32.0f * f.k) &&
          near(cap[0].max.y, short_button.max.y) && near(cap[0].max.x, short_button.max.x));
    float low = 1e9f, high = -1e9f;
    for (const HudQuad& q : f.quads(HudList::Text))
        if (start.contains({0.5f * (q.min.x + q.max.x), 0.5f * (q.min.y + q.max.y)})) {
            low = std::min(low, q.min.y);
            high = std::max(high, q.max.y);
        }
    CHECK(near(0.5f * (low + high), 0.5f * (start.min.y + start.max.y), 3.0f * f.gui.canvas().units_per_pixel_y));  // the caption, in the new height
    CHECK(f.d->control_at({0.5f * (start.min.x + start.max.x), start.min.y + 1.0f}) == f.d->find("IDC_START"));
}

// 0x1f14a0, 0x1f2090: radio art at its texture's size from the control's top left corner, the caption 14 units after it.
void test_radio_size(uint32_t w, uint32_t h) {
    Fixture f(w, h);
    const GuiRect strip = f.rect("IDC_STRIP"), bar = f.rect("IDC_BAR"), radio = f.rect("IDC_RADIO");
    CHECK(near(strip.width(), 23.0f * f.k) && near(strip.height(), 23.0f));  // a strip's leading square beside a label (#1541)
    CHECK(near(bar.width(), 175.0f * f.k) && near(bar.height(), 23.0f));
    CHECK(near(f.rect("IDC_NO_ART").width(), 206.0f * f.k) && near(f.rect("IDC_NO_ART").height(), 25.0f));  // drawn as a button
    CHECK(near(radio.width(), 120.0f * f.k) && near(radio.height(), 23.0f));
    const std::vector<GuiRect> dot = f.drawn("dot.tga");
    CHECK(dot.size() == 1 && near(dot[0].min.x, radio.min.x) && near(dot[0].width(), 23.0f * f.k) && near(dot[0].max.y, radio.max.y));
    const int32_t font = f.gui.control_font(*f.d, f.at("IDC_RADIO"));
    const float bearing = static_cast<float>(f.fonts.glyph(font, U'R')->origin_x) * f.unit_x();
    float left = 1e9f;
    for (const HudQuad& q : f.quads(HudList::Text))
        if (radio.contains({q.min.x, 0.5f * (q.min.y + q.max.y)})) left = std::min(left, q.min.x - bearing);
    CHECK(near(left, radio.min.x + (23.0f + 14.0f) * f.k, f.unit_x()));
}

// 0x1e9c40: the picture is drawn inside its border pieces; the screens that show the border set image_frame.
void test_image_border(uint32_t w, uint32_t h) {
    Fixture f(w, h);
    f.d->set_image("IDC_IMAGE", "map.tga");
    const GuiRect r = f.rect("IDC_IMAGE");
    const auto borders = [&] {
        const std::vector<GuiRect> left = f.drawn("left.tga");
        return std::count_if(left.begin(), left.end(), [&](const GuiRect& q) { return near(q.min.x, r.min.x) && near(q.width(), 2.0f * f.k); });
    };
    CHECK(borders() == 0);
    f.d->get("IDC_IMAGE")->image_frame = true;
    CHECK(borders() == 1);
    bool inside = false;
    for (const HudQuad& q : f.quads(HudList::Alpha))
        inside = inside || (q.page == kHudPageImageBase && near(q.min.x, r.min.x + 2.0f * f.k) && near(q.max.x, r.max.x - 2.0f * f.k) &&
                            near(q.max.y, r.max.y - 2.0f) && near(q.min.y, r.min.y + 3.0f));
    CHECK(inside);
}

// 0x1ee440: a static's lines are 1.05 line heights apart, the first at the control's top.
void test_text_line_pitch(uint32_t w, uint32_t h) {
    Fixture f(w, h);
    f.d->set_text("IDC_LINES", U"X\nX\nX");
    const GuiRect r = f.rect("IDC_LINES");
    std::vector<float> top;
    for (const HudQuad& q : f.quads(HudList::Text))
        if (r.contains({q.min.x, q.max.y})) top.push_back(q.max.y);
    const float pitch = 1.05f * f.line("IDC_LINES"), pixel = f.gui.canvas().units_per_pixel_y;
    CHECK(top.size() == 3);
    if (top.size() == 3) CHECK(near(top[0] - top[1], pitch, pixel) && near(top[0] - top[2], 2.0f * pitch, pixel));
    const FontMetrics& m = f.fonts.metrics(f.gui.control_font(*f.d, f.at("IDC_LINES")));
    const float bearing = static_cast<float>(m.ascent - f.fonts.glyph(f.gui.control_font(*f.d, f.at("IDC_LINES")), U'X')->origin_y) * pixel;
    if (top.size() == 3) CHECK(near(top[0], r.max.y - bearing, 1.5f * pixel));
    // 0x25b880: outlined or embossed text has int(screen height / 600 + 0.5) more pixels to a line.
    f.d->set_text("IDC_LINES_OUTLINED", U"X\nX\nX");
    const GuiRect o = f.rect("IDC_LINES_OUTLINED");
    float high = -1e9f, low = 1e9f;
    for (const HudQuad& q : f.quads(HudList::Text))
        if (o.contains({q.min.x, q.max.y})) {
            high = std::max(high, q.max.y);
            low = std::min(low, q.max.y);
        }
    const float effect = std::floor(static_cast<float>(h) / 600.0f + 0.5f) * pixel;
    CHECK(near(high - low, 2.0f * (pitch + 1.05f * effect), 3.0f * pixel) && high - low > 2.0f * pitch + 0.5f * effect);
}

// 0x1c4ed0, 0x1c4bc0, 0x1beec0, 0x1bf300, 0x1bf7e0: repeated <IDC_...> fonts, <Global_Default> entries and texture sets
// keep the first entry; repeated gadget keys in <Default> or <IDD_...> (including across two blocks of one dialog) keep the last.
void test_repeated_entries() {
    Fixture f(1024, 768);
    const GuiFontSpec& title = f.skin.font("IDD_LAYOUT_DIALOG", "IDC_TITLE", GuiGadgetType::Text, TextAlign::Left);
    CHECK(title.face == "First" && title.size == 12.0f);
    CHECK(f.skin.texture("IDD_LAYOUT_DIALOG", "IDC_BAR", "Radio_Off") == "strip.tga");

    const char* xml = R"(<GUIDialogs><Fonts>
  <Default>
    <Global_Default><Name>GlobalFirst</Name><Size>7</Size></Global_Default>
    <Global_Default><Name>GlobalSecond</Name><Size>9</Size></Global_Default>
    <Push_Button><Name>BtnFirst</Name><Size>8</Size></Push_Button>
    <Push_Button><Name>BtnLast</Name><Size>10</Size></Push_Button>
  </Default>
  <IDD_REPEAT_DIALOG>
    <Global_Default><Name>DlgGlobalFirst</Name><Size>11</Size></Global_Default>
    <Global_Default><Name>DlgGlobalSecond</Name><Size>13</Size></Global_Default>
    <L_Text><Name>TextFirst</Name><Size>8</Size></L_Text>
    <L_Text><Name>TextMid</Name><Size>9</Size></L_Text>
  </IDD_REPEAT_DIALOG>
  <IDD_REPEAT_DIALOG>
    <L_Text><Name>TextLast</Name><Size>12</Size></L_Text>
  </IDD_REPEAT_DIALOG>
  <IDC_CTRL><Name>CtrlFirst</Name><Size>14</Size></IDC_CTRL>
  <IDC_CTRL><Name>CtrlSecond</Name><Size>16</Size></IDC_CTRL>
</Fonts></GUIDialogs>)";
    GuiSkin skin;
    CHECK(skin.parse(data::XmlDocument::parse(std::string_view(xml), "GUIDialogs.xml").root()));
    const GuiFontSpec& global_def = skin.font("IDD_OTHER", "IDC_ANY", GuiGadgetType::Text, TextAlign::Center);
    CHECK(global_def.face == "GlobalFirst" && global_def.size == 7.0f);
    const GuiFontSpec& def_btn = skin.font("IDD_OTHER", "IDC_ANY", GuiGadgetType::PushButton, TextAlign::Left);
    CHECK(def_btn.face == "BtnLast" && def_btn.size == 10.0f);
    const GuiFontSpec& dlg_text = skin.font("IDD_REPEAT_DIALOG", "IDC_ANY", GuiGadgetType::Text, TextAlign::Left);
    CHECK(dlg_text.face == "TextLast" && dlg_text.size == 12.0f);
    const GuiFontSpec& dlg_btn = skin.font("IDD_REPEAT_DIALOG", "IDC_ANY", GuiGadgetType::PushButton, TextAlign::Left);
    CHECK(dlg_btn.face == "DlgGlobalFirst" && dlg_btn.size == 11.0f);
    const GuiFontSpec& ctrl = skin.font("IDD_REPEAT_DIALOG", "IDC_CTRL", GuiGadgetType::Text, TextAlign::Left);
    CHECK(ctrl.face == "CtrlFirst" && ctrl.size == 14.0f);
}

// Resize and UI scale changes with a dialog open: placement, sideways stretch, font height, list whole-row fitting
// (both shrinking and growing back from the .rc height) and combo drop-down rows all follow the new canvas.
void test_resize_and_ui_scale() {
    Fixture f(1024, 768);
    f.d->set_items("IDC_LIST", std::vector<std::u32string>(40, U"X"));
    f.d->set_items("IDC_COMBO", std::vector<std::u32string>(40, U"X"), 0);

    // 1024 x 768 (4:3, fitted): 8 pt -> int(int(768*96/600)*8/72) = 13 px = 13.0 canvas units -> 14 rows = 190.0.
    CHECK(near(f.d->rect().width(), 900.0f) && near(f.d->origin().x, -450.0f) && near(f.d->origin().y, 350.0f));
    CHECK(near(f.rect("IDC_LIST").width(), 300.0f) && near(f.rect("IDC_LIST").height(), 190.0f));
    CHECK(f.gui.scroll_bar(*f.d, f.at("IDC_LIST")).vis == 14);
    CHECK(f.gui.combo_rows(*f.d, f.at("IDC_COMBO")) == 9);

    // Resize to 2560 x 1440 (16:9, k = 4/3): 8 pt -> 25 px, units_per_pixel_y = 768/1440 -> line = 40/3 -> 14 rows = 194.667.
    f.gui.resize(2560, 1440);
    const float k169 = 4.0f / 3.0f;
    CHECK(near(f.d->stretch_x(), k169) && near(f.d->rect().width(), 900.0f * k169) && near(f.d->origin().x, -450.0f * k169));
    CHECK(near(f.rect("IDC_START").width(), 120.0f * k169) && near(f.rect("IDC_START").height(), 32.0f));
    CHECK(near(f.rect("IDC_LIST").width(), 300.0f * k169) && near(f.rect("IDC_LIST").height(), 14.0f * (40.0f / 3.0f) + 8.0f));
    CHECK(f.gui.scroll_bar(*f.d, f.at("IDC_LIST")).vis == 14);
    CHECK(!f.quads(HudList::Alpha).empty() && !f.quads(HudList::Text).empty());

    // Raise UI scale to 200 % at 2560 x 1440: layout stays fitted, text grows by 4/3 (text_height = 1920 -> 34 px -> 272/15 units -> 10 rows).
    f.gui.set_ui_scale(2.0f);
    f.gui.resize(2560, 1440);
    const float big_line = 34.0f * (768.0f / 1440.0f);
    CHECK(near(f.rect("IDC_LIST").height(), 10.0f * big_line + 8.0f));
    CHECK(f.gui.scroll_bar(*f.d, f.at("IDC_LIST")).vis == 10);
    CHECK(f.gui.combo_rows(*f.d, f.at("IDC_COMBO")) == 7);

    // Lower UI scale to 50 % at 2560 x 1440: canvas doubles (1536 tall), text_height = 720 -> 12 px -> 12.8 units -> 15 rows = 200.0.
    // Confirms fit_to_skin resets fitted height and grows back toward the .rc height instead of staying stuck at 10 rows.
    f.gui.set_ui_scale(0.5f);
    f.gui.resize(2560, 1440);
    CHECK(near(f.rect("IDC_LIST").height(), 15.0f * 12.8f + 8.0f));
    CHECK(f.gui.scroll_bar(*f.d, f.at("IDC_LIST")).vis == 15);
    CHECK(f.gui.combo_rows(*f.d, f.at("IDC_COMBO")) == 9);
    CHECK(near(f.rect("IDC_START").height(), 32.0f));

    // Return to 1024 x 768 fitted: exact initial geometry restored.
    f.gui.set_ui_scale(0.0f);
    f.gui.resize(1024, 768);
    CHECK(near(f.d->rect().width(), 900.0f) && near(f.rect("IDC_LIST").height(), 190.0f));
    CHECK(f.gui.scroll_bar(*f.d, f.at("IDC_LIST")).vis == 14);
}

// Hiding and showing a control again: hidden controls neither draw, take clicks, nor resolve loose textures; once shown
// again they refit to the current canvas (even after a resize / UI scale change while hidden), draw and take clicks.
void test_hide_and_show_control() {
    Fixture f(1024, 768);
    f.d->set_items("IDC_LIST", std::vector<std::u32string>(40, U"X"));

    // IDC_HIDDEN_LOGO starts NOT WS_VISIBLE: open() and build() must not request its loose texture or draw it.
    (void)f.quads(HudList::Alpha);
    CHECK(f.hidden_resolves == 0);
    CHECK(f.d->control_at({f.d->origin().x + 560.0f + 10.0f, f.d->origin().y - 400.0f - 10.0f}) < 0);

    // Hide visible controls, verify neither draws nor hits, then resize + scale while hidden.
    const GuiRect start_before = f.rect("IDC_START");
    CHECK(f.d->control_at({0.5f * (start_before.min.x + start_before.max.x), 0.5f * (start_before.min.y + start_before.max.y)}) ==
          f.d->find("IDC_START"));
    CHECK(f.d->show("IDC_START", false));
    CHECK(f.d->show("IDC_LIST", false));
    CHECK(f.d->control_at({0.5f * (start_before.min.x + start_before.max.x), 0.5f * (start_before.min.y + start_before.max.y)}) < 0);
    std::vector<GuiRect> caps_hidden = f.drawn("cap.tga");
    std::erase_if(caps_hidden, [&](const GuiRect& q) { return !near(q.max.y, start_before.max.y); });
    CHECK(caps_hidden.empty());

    f.gui.set_ui_scale(2.0f);
    f.gui.resize(2560, 1440);
    CHECK(f.hidden_resolves == 0);

    // Show all three again and build(): IDC_LIST refits to the new scale (10 rows), IDC_START redraws and hits,
    // and IDC_HIDDEN_LOGO resolves and fits to 128 x 128.
    CHECK(f.d->show("IDC_START", true));
    CHECK(f.d->show("IDC_LIST", true));
    CHECK(f.d->show("IDC_HIDDEN_LOGO", true));
    (void)f.quads(HudList::Alpha);
    const float k169 = 4.0f / 3.0f;
    const float big_line = 34.0f * (768.0f / 1440.0f);
    CHECK(f.hidden_resolves > 0);
    const GuiRect hidden_logo = f.rect("IDC_HIDDEN_LOGO");
    CHECK(near(hidden_logo.width(), 128.0f * k169) && near(hidden_logo.height(), 128.0f));
    CHECK(f.d->control_at({0.5f * (hidden_logo.min.x + hidden_logo.max.x), 0.5f * (hidden_logo.min.y + hidden_logo.max.y)}) ==
          f.d->find("IDC_HIDDEN_LOGO"));
    const GuiRect start_after = f.rect("IDC_START");
    CHECK(near(start_after.width(), 120.0f * k169) && near(start_after.height(), 32.0f));
    CHECK(f.d->control_at({0.5f * (start_after.min.x + start_after.max.x), start_after.min.y + 1.0f}) == f.d->find("IDC_START"));
    std::vector<GuiRect> caps_shown = f.drawn("cap.tga");
    std::erase_if(caps_shown, [&](const GuiRect& q) { return !near(q.max.y, start_after.max.y); });
    CHECK(caps_shown.size() == 2);
    CHECK(near(f.rect("IDC_LIST").height(), 10.0f * big_line + 8.0f));
    CHECK(f.gui.scroll_bar(*f.d, f.at("IDC_LIST")).vis == 10);
}

// Missing skin textures, missing <Fonts> block, and a rasterizer that fails to create any font: layout falls back cleanly
// to .rc sizes / defaults without crashing or producing degenerate geometry.
void test_missing_skin_and_font() {
    DialogScript script;
    std::string err;
    CHECK(script.parse(kRc, &err));

    // 1. Missing skin textures (empty <Textures/>, empty atlas, no image resolver).
    {
        GuiSkin empty_tex_skin;
        const char* xml = R"(<GUIDialogs><Textures></Textures><Fonts>
          <Default><Global_Default><Name>Arial</Name><Size>8</Size></Global_Default></Default>
        </Fonts></GUIDialogs>)";
        CHECK(empty_tex_skin.parse(data::XmlDocument::parse(std::string_view(xml), "GUIDialogs.xml").root()));
        TextureAtlas empty_atlas;
        auto raster = make_box_rasterizer();
        FontCache fonts{*raster};
        GuiManager gui;
        gui.init(script, empty_tex_skin, empty_atlas, fonts);
        gui.resize(2560, 1440);
        GuiDialog* d = gui.open("IDD_LAYOUT_DIALOG");
        CHECK(d != nullptr);
        const float k = d->stretch_x();
        d->set_items("IDC_LIST", std::vector<std::u32string>(40, U"X"));
        d->set_items("IDC_COMBO", std::vector<std::u32string>(20, U"X"), 0);
        d->set_image("IDC_IMAGE", "map.tga");
        d->get("IDC_IMAGE")->image_frame = true;

        const auto at = [&](std::string_view id) { return static_cast<size_t>(d->find(id)); };
        // Without skin textures, buttons/radios keep their .rc sizes, combo field falls back to 15, list margin is 0,
        // scroll bar falls back to 12, and picture rect equals its control rect.
        CHECK(near(d->control_rect(at("IDC_START")).width(), 120.0f * k) && near(d->control_rect(at("IDC_START")).height(), 24.0f));
        CHECK(near(d->control_rect(at("IDC_LOGO")).width(), 118.0f * k) && near(d->control_rect(at("IDC_LOGO")).height(), 118.0f));
        CHECK(near(d->control_rect(at("IDC_RADIO")).width(), 120.0f * k) && near(d->control_rect(at("IDC_RADIO")).height(), 10.0f));
        CHECK(near(gui.combo_field_height(*d, at("IDC_COMBO")), 15.0f));
        CHECK(near(d->combo_field(at("IDC_COMBO")).height(), 15.0f));
        const GuiManager::ListLayout list = gui.list_layout(*d, at("IDC_LIST"));
        CHECK(near(list.margin.x, 0.0f) && near(list.margin.y, 0.0f));
        CHECK(near(list.frame.width(), (300.0f - 12.0f) * k));
        CHECK(gui.scroll_bar(*d, at("IDC_LIST")).active);
        const GuiRect img_ctrl = d->control_rect(at("IDC_IMAGE")), img_inner = gui.image_rect(*d, at("IDC_IMAGE"));
        CHECK(near(img_inner.min.x, img_ctrl.min.x) && near(img_inner.max.x, img_ctrl.max.x) &&
              near(img_inner.min.y, img_ctrl.min.y) && near(img_inner.max.y, img_ctrl.max.y));

        HudDrawList dl;
        gui.build(dl, 0.0);
        CHECK(!dl.items(0, HudList::Alpha).empty());  // fallback_art draws stand-ins
        gui.style().fallback_art = false;
        HudDrawList dl_plain;
        gui.build(dl_plain, 0.0);
        CHECK(dl_plain.items(0, HudList::Alpha).empty());
    }

    // 2. Missing font (rasterizer refuses every font request -> control_font returns -1).
    {
        struct NullRasterizer final : GlyphRasterizer {
            int32_t create_font(const FontRequest&, FontMetrics&) override { return -1; }
            bool rasterize(int32_t, char32_t, GlyphBitmap&) override { return false; }
            const char* name() const override { return "null"; }
        };
        GuiSkin skin;
        CHECK(skin.parse(data::XmlDocument::parse(std::string_view(kSkinXml), "GUIDialogs.xml").root()));
        TextureAtlas atlas;
        populate_atlas(atlas);
        NullRasterizer null_raster;
        FontCache fonts{null_raster};
        GuiManager gui;
        gui.init(script, skin, atlas, fonts);
        gui.resize(1024, 768);
        GuiDialog* d = gui.open("IDD_LAYOUT_DIALOG");
        CHECK(d != nullptr);
        d->set_items("IDC_LIST", std::vector<std::u32string>(40, U"Item"));
        d->set_items("IDC_COMBO", std::vector<std::u32string>(20, U"Choice"), 0);
        d->get("IDC_COMBO")->open = true;
        d->set_text("IDC_LINES", U"One\nTwo");
        d->set_text("IDC_LINES_OUTLINED", U"One\nTwo");

        const size_t list_i = static_cast<size_t>(d->find("IDC_LIST"));
        CHECK(gui.control_font(*d, list_i) == -1);
        // row_height falls back to 12.0; with 2 x 2 = 4-unit top/bottom margins: floor((200 - 8)/12) = 16 rows -> 200.0.
        const GuiManager::ListLayout list = gui.list_layout(*d, list_i);
        CHECK(near(list.row_height, 12.0f) && near(d->control_rect(list_i).height(), 16.0f * 12.0f + 8.0f));
        CHECK(gui.scroll_bar(*d, list_i).vis == 16);
        Vec2f pt;
        CHECK(gui.list_row_point(*d, "IDC_LIST", 2, pt) && list.row_at(pt.y) == 2);
        CHECK(gui.wrap_list_items(*d, "IDC_LIST"));
        CHECK(gui.set_paragraphs(*d, "IDC_PLAIN_LIST", {U"Alpha\nBeta"}, {255, 255, 255, 255}));

        gui.resize(2560, 1440);
        HudDrawList dl;
        gui.build(dl, 0.0);
        CHECK(dl.items(0, HudList::Text).empty());
        CHECK(!dl.items(0, HudList::Alpha).empty());
    }

    // 3. Skin with <Textures> only and no <Fonts> section: uses default GuiFontSpec cleanly.
    {
        GuiSkin no_fonts_skin;
        const char* xml = R"(<GUIDialogs><Textures File="MT_CommandBar"><Default>
          <Button_Middle>middle.tga</Button_Middle>
        </Default></Textures></GUIDialogs>)";
        CHECK(no_fonts_skin.parse(data::XmlDocument::parse(std::string_view(xml), "GUIDialogs.xml").root()));
        TextureAtlas atlas;
        atlas.texture_width = atlas.texture_height = 64;
        atlas.add({"middle.tga", 0, 0, 32, 32, true});
        auto raster = make_box_rasterizer();
        FontCache fonts{*raster};
        GuiManager gui;
        gui.init(script, no_fonts_skin, atlas, fonts);
        gui.resize(1024, 768);
        GuiDialog* d = gui.open("IDD_LAYOUT_DIALOG");
        CHECK(d != nullptr);
        CHECK(near(d->control_rect(static_cast<size_t>(d->find("IDC_START"))).height(), 32.0f));
        CHECK(gui.control_font(*d, static_cast<size_t>(d->find("IDC_START"))) >= 0);
        HudDrawList dl;
        gui.build(dl, 0.0);
        CHECK(!dl.items(0, HudList::Text).empty());
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_ui_dialog_layout_tests") {
    for (const auto& [w, h] : {std::pair{1024u, 768u}, std::pair{2560u, 1440u}}) {
        test_dialog_frame(w, h);
        test_list_layout(w, h);
        test_combo_layout(w, h);
        test_button_size(w, h);
        test_radio_size(w, h);
        test_image_border(w, h);
        test_text_line_pitch(w, h);
    }
    test_repeated_entries();
    test_resize_and_ui_scale();
    test_hide_and_show_control();
    test_missing_skin_and_font();
    if (g_fail) {
        std::printf("alamo_ui_dialog_layout_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_ui_dialog_layout_tests: all passed\n");
    return 0;
}
