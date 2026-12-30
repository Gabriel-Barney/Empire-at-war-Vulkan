// alamo_ui_colour_arrows_tests (CPU): colour combos draw the item text in the item colour (legacy docs/re/UI.md
// §3.7.1: no filled box, glyph through the control font, centred / left-justified field text, trailing characters
// dropped when too wide), the tech-tree arrow art, icon tints, the battle-end arrows and the fleet summary dividers
// (§3.7.2), the key-binding fields (#1033) and the slider step buttons (#1035).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "alamo/data/xml.hpp"
#include "alamo/ui/gui_dialog.hpp"
#include "alamo/ui/gui_info_screens.hpp"
#include "alamo/ui/gui_resource.hpp"
#include "alamo/ui/gui_screens.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using namespace alamo::ui;

using ::alamo::test::g_fail;

namespace {

// Trimmed copies of the shipped dialogs (same ids), plus two plain test combos in the LAN lobby one (only a host for the
// generic combo / list box draw tests; the lobby screens themselves were removed with multiplayer).
const char* kRc = R"RC(
IDD_LAN_LOBBY_DIALOG DIALOGEX 0, 0, 955, 701
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
FONT 8, "MS Sans Serif", 0, 0, 0x0
BEGIN
    COMBOBOX        IDC_LAN_COLOR_SELECT,856,53,73,169,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_TEST_COMBO_A,100,53,80,169,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_TEST_COMBO_B,300,53,160,169,CBS_DROPDOWNLIST | WS_TABSTOP
    LISTBOX         IDC_PLAYER_LIST,721,130,234,402,LBS_NOINTEGRALHEIGHT | WS_VSCROLL
END

IDD_LAN_STAGING_DIALOG DIALOGEX 0, 0, 955, 701
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
FONT 8, "MS Sans Serif", 0, 0, 0x0
BEGIN
    LISTBOX         IDC_STAGING_MAP_LIST,221,140,232,197,LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_0,495,68,155,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_FACTION_0,654,68,115,120,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_COLOR_0,773,68,75,216,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_0,854,68,95,192,CBS_DROPDOWNLIST | WS_TABSTOP
END

IDD_BATTLE_END_DIALOG DIALOGEX 0, 0, 913, 667
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
FONT 8, "MS Sans Serif", 0, 0, 0x1
BEGIN
    DEFPUSHBUTTON   "Continue",IDC_CONTINUE_BUTTON,522,609,321,24
    LTEXT           "Win lose",IDC_TITLE_STATIC,36,34,838,17
    CONTROL         "",IDC_RIGHT_ARROW1,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,51,246,255,14
    CONTROL         "",IDC_RIGHT_ARROW2,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,497,246,255,14
END

IDD_TECH_TREE_EMPIRE DIALOGEX 0, 0, 884, 606
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
FONT 8, "MS Sans Serif", 0, 0, 0x0
BEGIN
    CONTROL         "",IDC_RIGHT_ARROW0,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,100,150,30,14
    CONTROL         "",IDC_RIGHT_ARROW21,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,20,300,845,14
    CONTROL         "",IDC_RIGHT_ARROW99,"PETROGLYPH_DIALOG_IMAGE",NOT WS_VISIBLE | WS_TABSTOP,20,320,30,14
    CONTROL         "",IDC_DRIGHT_ARROW3,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,150,150,30,14
    CONTROL         "",IDC_RRIGHT_ARROW5,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,200,150,30,14
    CONTROL         "",IDC_DOWN_ARROW7,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,250,150,14,30
    CONTROL         "",IDC_DOWN_ARROW8,"PETROGLYPH_DIALOG_IMAGE",NOT WS_VISIBLE | WS_TABSTOP,280,150,14,30
    CONTROL         "",IDC_TECHTREE_Locked_Unit,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,100,100,40,40
    CONTROL         "",IDC_TECHTREE_Available_Unit,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,150,100,40,40
    CONTROL         "",IDC_TECHTREE_Researched_Unit,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,200,100,40,40
END

IDD_SUMMARY_SCREEN_FLEETS DIALOGEX 0, 0, 884, 606
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
FONT 8, "MS Sans Serif", 0, 0, 0x0
BEGIN
    CONTROL         "Custom1",IDC_PLANET_ICON0,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,30,90,30,30
    LTEXT           "planet name0",IDC_PLANET_NAME0,64,95,100,10
    CONTROL         " ",IDC_HEROES_DIVIDERS0,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,20,130,824,14
    CONTROL         "Custom1",IDC_PLANET_ICON1,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,30,150,30,30
    LTEXT           "planet name1",IDC_PLANET_NAME1,64,155,100,10
    CONTROL         " ",IDC_HEROES_DIVIDERS1,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,20,190,824,14
    CONTROL         "Custom1",IDC_PLANET_ICON2,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,30,210,30,30
    LTEXT           "planet name2",IDC_PLANET_NAME2,64,215,100,10
END

IDD_KEYBOARD_OPTIONS_DIALOG DIALOGEX 0, 0, 880, 542
STYLE DS_SETFONT | DS_MODALFRAME | DS_FIXEDSYS | WS_POPUP | WS_CAPTION | WS_SYSMENU
FONT 8, "MS Shell Dlg", 400, 0, 0x1
BEGIN
    LTEXT           "TEXT_GROUP_1_SELECT",IDC_STATIC,30,65,235,23
    EDITTEXT        IDC_EDIT_GROUP_1_SELECT,303,60,108,15,ES_CENTER | ES_AUTOHSCROLL
    EDITTEXT        IDC_EDIT_GROUP_2_SELECT,303,85,108,15,ES_CENTER | ES_AUTOHSCROLL
    EDITTEXT        IDC_TEST_TALL_EDIT,303,200,108,40,ES_AUTOHSCROLL
END

IDD_GAMEPLAY_OPTIONS_DIALOG DIALOGEX 0, 0, 540, 542
STYLE DS_SETFONT | DS_MODALFRAME | DS_FIXEDSYS | WS_POPUP | WS_CAPTION | WS_SYSMENU
FONT 8, "MS Shell Dlg", 400, 0, 0x1
BEGIN
    CONTROL         "",IDC_GAME_SPEED_SLIDER,"msctls_trackbar32",TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,282,94,200,14
    CONTROL         "",IDC_TEST_VERT_SLIDER,"msctls_trackbar32",TBS_VERT | TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,20,97,26,361
END

IDD_SELECT_TUTORIAL_DIALOG DIALOGEX 0, 0, 660, 390
STYLE DS_SETFONT | DS_MODALFRAME | DS_FIXEDSYS | WS_POPUP | WS_CAPTION | WS_SYSMENU
FONT 8, "MS Shell Dlg", 400, 0, 0x1
BEGIN
    CTEXT           "Enter the Galactic Conquest menu below...",IDC_INTERNET_DIALOG_HEADER,60,12,510,21
    LISTBOX         IDC_STAGING_MAP_LIST,31,40,628,178,LBS_SORT | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    GROUPBOX        "Static",IDC_STATIC,32,221,601,110
    LTEXT           "",IDC_CAMPAIGN_DESCRIPTION,46,231,580,93
    PUSHBUTTON      "Cancel",IDC_CANCEL_BUTTON,32,346,168,18
    PUSHBUTTON      "Start Game",IDC_PLAY_BUTTON,466,346,167,18
END
)RC";

// Per-control fonts as in GUIDialogs.xml: the colour combos use a big Arial Unicode MS glyph squashed by Stretch_Factor.
const char* kSkinXml = R"(<GUIDialogs><Textures File="MT_CommandBar"><Default>
  <Frame_Background>i_dialogue_00.tga</Frame_Background>
  <Scanlines>i_scan_lines.tga</Scanlines>
  <Dial_Left>i_dial_left.tga</Dial_Left><Dial_Middle>i_dial_middle.tga</Dial_Middle><Dial_Right>i_dial_right.tga</Dial_Right>
  <Dial_Tab>i_dial_tab.tga</Dial_Tab>
  <Dial_Minus>i_dial_minus.tga</Dial_Minus><Dial_Minus_Mouse_Over>i_dial_minus_over.tga</Dial_Minus_Mouse_Over>
  <Dial_Minus_Pressed>i_dial_minus_pressed.tga</Dial_Minus_Pressed>
  <Dial_Plus>i_dial_plus.tga</Dial_Plus><Dial_Plus_Mouse_Over>i_dial_plus_over.tga</Dial_Plus_Mouse_Over>
  <Dial_Plus_Pressed>i_dial_plus_pressed.tga</Dial_Plus_Pressed>
  <Scroll_Up_Button>i_scroll_up.tga</Scroll_Up_Button>
</Default><IDD_SELECT_TUTORIAL_DIALOG>
  <Small_Frame_Background>i_field_bg.tga</Small_Frame_Background>
</IDD_SELECT_TUTORIAL_DIALOG><IDD_KEYBOARD_OPTIONS_DIALOG>
  <Small_Frame_Background>i_field_bg.tga</Small_Frame_Background>
  <Small_Frame_Top>i_field_top.tga</Small_Frame_Top>
  <Small_Frame_Bottom>i_field_bottom.tga</Small_Frame_Bottom>
</IDD_KEYBOARD_OPTIONS_DIALOG></Textures><Fonts><Default><Global_Default><Name>Arial</Name><Size>8</Size></Global_Default>
  <Edit_Box><Name>Arial Unicode MS</Name><Size>9</Size></Edit_Box></Default>
  <IDC_PLAYER_COLOR_0><Name>Arial Unicode MS</Name><Character_Padding>0</Character_Padding><Stretch_Factor>.25</Stretch_Factor>
    <Size>35</Size><Bottom_Color>33,37,47,255</Bottom_Color><Top_Color>33,37,47,255</Top_Color><Emboss>No</Emboss><Outline>No</Outline></IDC_PLAYER_COLOR_0>
  <IDC_LAN_COLOR_SELECT><Name>Arial Unicode MS</Name><Character_Padding>0</Character_Padding><Stretch_Factor>.20</Stretch_Factor>
    <Size>30</Size><Bottom_Color>33,37,47,255</Bottom_Color><Top_Color>33,37,47,255</Top_Color><Emboss>No</Emboss><Outline>No</Outline></IDC_LAN_COLOR_SELECT>
</Fonts></GUIDialogs>)";

constexpr Rgba8 kWhite{255, 255, 255, 255};
constexpr Rgba8 kRed{210, 20, 30, 255}, kGreen{12, 200, 77, 255}, kBlue{30, 60, 230, 255};

struct Fix {
    DialogScript script;
    GuiSkin skin;
    TextureAtlas atlas;
    TextDatabase text;
    std::unique_ptr<GlyphRasterizer> raster = make_box_rasterizer();
    FontCache fonts{*raster};
    GuiManager gui;
    double now = 10.0;
    Fix() {
        std::string err;
        script.parse(kRc, &err);
        const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(kSkinXml), "GUIDialogs.xml");
        skin.parse(doc.root());
        atlas.texture_width = atlas.texture_height = 256;
        atlas.add({"i_dialogue_00.tga", 0, 0, 16, 16, true});
        atlas.add({"i_scan_lines.tga", 32, 0, 16, 16, true});
        atlas.add({"i_field_bg.tga", 64, 0, 16, 16, true});
        atlas.add({"i_field_top.tga", 96, 0, 16, 3, true});      // the edit field's top and bottom borders: 3 units each
        atlas.add({"i_field_bottom.tga", 128, 0, 16, 3, true});
        atlas.add({"i_scroll_up.tga", 160, 0, 26, 25, true});
        // the slider art at MT_CommandBar's sizes: caps 5x24 / 6x24, middle 30x24, tab 45x21, step buttons 22x24
        atlas.add({"i_dial_left.tga", 0, 32, 5, 24, true});
        atlas.add({"i_dial_middle.tga", 8, 32, 30, 24, true});
        atlas.add({"i_dial_right.tga", 40, 32, 6, 24, true});
        atlas.add({"i_dial_tab.tga", 48, 32, 45, 21, true});
        atlas.add({"i_dial_minus.tga", 0, 64, 22, 24, true});
        atlas.add({"i_dial_minus_over.tga", 24, 64, 22, 24, true});
        atlas.add({"i_dial_minus_pressed.tga", 48, 64, 22, 24, true});
        atlas.add({"i_dial_plus.tga", 72, 64, 22, 24, true});
        atlas.add({"i_dial_plus_over.tga", 96, 64, 22, 24, true});
        atlas.add({"i_dial_plus_pressed.tga", 120, 64, 22, 24, true});
        gui.init(script, skin, atlas, fonts, &text);
        gui.resize(1024, 768);
    }
    HudDrawList draw() {
        HudDrawList dl;
        gui.build(dl, now);
        return dl;
    }
};

std::vector<HudQuad> list_quads(const HudDrawList& dl, HudList l) {
    std::vector<HudQuad> out;
    for (uint32_t layer = 0; layer < kHudLayers; ++layer)
        for (const HudQuad& q : dl.items(layer, l)) out.push_back(q);
    return out;
}
struct Bounds {
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    size_t n = 0;
};
Bounds bounds(const std::vector<HudQuad>& qs) {
    Bounds b;
    for (const HudQuad& q : qs) {
        b.x0 = std::min(b.x0, q.min.x);
        b.x1 = std::max(b.x1, q.max.x);
        b.y0 = std::min(b.y0, q.min.y);
        b.y1 = std::max(b.y1, q.max.y);
        ++b.n;
    }
    return b;
}
bool any_colour(const std::vector<HudQuad>& qs, Rgba8 c) {
    for (const HudQuad& q : qs)
        if (q.color == c) return true;
    return false;
}
bool all_colour(const std::vector<HudQuad>& qs, Rgba8 c) {
    for (const HudQuad& q : qs)
        if (!(q.color == c) || q.gradient) return false;
    return !qs.empty();
}
// The closed combo field the draw code uses (no pop-down texture in the test atlas -> button as wide as the field is tall).
GuiRect field_of(const GuiDialog& d, std::string_view id, float* button_width) {
    GuiRect r = d.control_rect(static_cast<size_t>(d.find(id)));
    r.min.y = r.max.y - std::min(r.height(), 15.0f);
    if (button_width) *button_width = r.height();
    return r;
}
// Closes every combo but the one under test so only its text is on screen.
void clear_other_combos(GuiDialog& d, std::string_view keep) {
    for (const char* id : {"IDC_LAN_COLOR_SELECT", "IDC_TEST_COMBO_A", "IDC_TEST_COMBO_B"})
        if (!(std::string_view(id) == keep)) d.set_items(id, {}, -1);
}

void test_colour_combo_text() {
    Fix f;
    GuiDialog* d = f.gui.open("IDD_LAN_LOBBY_DIALOG");
    CHECK(d != nullptr);
    if (!d) return;
    clear_other_combos(*d, "IDC_LAN_COLOR_SELECT");
    GuiControl* c = d->get("IDC_LAN_COLOR_SELECT");
    c->items = {U"█", U"█", U"█"};
    c->item_colors = {kRed, kGreen, kBlue};
    c->selected = 1;
    {  // closed field: one glyph in the item colour (flat), no filled box, a flat wide bar through the per-control font
        const HudDrawList dl = f.draw();
        const std::vector<HudQuad> text = list_quads(dl, HudList::Text);
        CHECK(text.size() == 1 && all_colour(text, kGreen));
        for (Rgba8 col : {kRed, kGreen, kBlue}) CHECK(!any_colour(list_quads(dl, HudList::Alpha), col));
        if (!text.empty()) {  // Arial Unicode MS 30, Stretch_Factor 0.2: height scaled, width kept
            const float w = text[0].max.x - text[0].min.x, h = text[0].max.y - text[0].min.y;
            CHECK(w > 2.0f * h && h > 0.0f);
        }
    }
    {  // a disabled combo keeps its item colour
        c->enabled = false;
        const std::vector<HudQuad> text = list_quads(f.draw(), HudList::Text);
        CHECK(text.size() == 1 && all_colour(text, kGreen));
        c->enabled = true;
    }
    {  // open: every drop-down row is a glyph in its own colour
        c->open = true;
        const HudDrawList dl = f.draw();
        const std::vector<HudQuad> text = list_quads(dl, HudList::Text);
        CHECK(text.size() == 4 && any_colour(text, kRed) && any_colour(text, kGreen) && any_colour(text, kBlue));
        for (Rgba8 col : {kRed, kGreen, kBlue}) CHECK(!any_colour(list_quads(dl, HudList::Alpha), col));
        c->open = false;
    }
    {  // the staging combo's font (Arial Unicode MS 35 at 0.25) squashes more than the LAN one
        f.gui.close("IDD_LAN_LOBBY_DIALOG");
        GuiDialog* s = f.gui.open("IDD_LAN_STAGING_DIALOG");
        GuiControl* pc = s ? s->get("IDC_PLAYER_COLOR_0") : nullptr;
        CHECK(pc != nullptr);
        if (pc) {
            for (const char* id : {"IDC_PLAYER_NAME_0", "IDC_PLAYER_FACTION_0", "IDC_PLAYER_TEAM_0"}) s->set_items(id, {}, -1);
            pc->items = {U"■", U"■"};
            pc->item_colors = {kRed, kBlue};
            pc->selected = 0;
            const std::vector<HudQuad> text = list_quads(f.draw(), HudList::Text);
            CHECK(text.size() == 1 && all_colour(text, kRed));
            if (!text.empty()) CHECK((text[0].max.x - text[0].min.x) > 2.0f * (text[0].max.y - text[0].min.y));
        }
    }
}

void test_list_box_colours() {
    Fix f;
    GuiDialog* d = f.gui.open("IDD_LAN_LOBBY_DIALOG");
    if (!d) {
        CHECK(false);
        return;
    }
    clear_other_combos(*d, "");
    GuiControl* l = d->get("IDC_PLAYER_LIST");
    l->items = {U"AAA", U"BBB"};
    l->item_colors = {kRed, kBlue};
    const HudDrawList dl = f.draw();
    const std::vector<HudQuad> text = list_quads(dl, HudList::Text);
    CHECK(text.size() == 6 && any_colour(text, kRed) && any_colour(text, kBlue));
    for (Rgba8 col : {kRed, kBlue}) CHECK(!any_colour(list_quads(dl, HudList::Alpha), col));
}

// legacy docs/re/UI.md §3.7.3: a row wider than the list box drops trailing characters until it fits; the glyphs keep their
// width (no squeeze) and the item keeps its whole text.
void test_list_box_long_row() {
    Fix f;
    GuiDialog* d = f.gui.open("IDD_LAN_LOBBY_DIALOG");
    if (!d) {
        CHECK(false);
        return;
    }
    clear_other_combos(*d, "");
    GuiControl* l = d->get("IDC_PLAYER_LIST");
    const GuiRect lr = d->control_rect(static_cast<size_t>(d->find("IDC_PLAYER_LIST")));
    l->items = {U"A"};
    const std::vector<HudQuad> one = list_quads(f.draw(), HudList::Text);
    CHECK(one.size() == 1);
    const float glyph_w = one.empty() ? 0.0f : one[0].max.x - one[0].min.x;
    const std::u32string long_row(400, U'A');
    l->items = {long_row};
    const std::vector<HudQuad> text = list_quads(f.draw(), HudList::Text);
    CHECK(!text.empty() && text.size() < long_row.size());
    const Bounds b = bounds(text);
    CHECK(b.x1 <= lr.max.x && b.x0 >= lr.min.x);
    for (const HudQuad& q : text) CHECK(std::fabs((q.max.x - q.min.x) - glyph_w) < 0.01f);
    CHECK(l->items[0] == long_row);
    // #2188: a wrapped row is never cut, wherever the list's edge falls inside a glyph.
    std::u32string words;
    for (int k = 0; k < 40; ++k) words += U"A ";
    for (float scale = 0.8f; scale < 1.0f; scale += 0.01f) {
        l->scale.x = scale;
        l->items = {words};
        CHECK(f.gui.wrap_list_items(*d, "IDC_PLAYER_LIST") && l->items.size() > 1);
        CHECK(list_quads(f.draw(), HudList::Text).size() == 40);
    }
}

void test_combo_field_text() {
    Fix f;
    GuiDialog* d = f.gui.open("IDD_LAN_LOBBY_DIALOG");
    if (!d) {
        CHECK(false);
        return;
    }
    clear_other_combos(*d, "IDC_TEST_COMBO_B");
    GuiControl* c = d->get("IDC_TEST_COMBO_B");
    c->items = {U"Hello"};
    c->selected = 0;
    float bw = 0.0f;
    const GuiRect fr = field_of(*d, "IDC_TEST_COMBO_B", &bw);
    {  // centred in the field left of the pop-down button, vertically inside the field
        const Bounds b = bounds(list_quads(f.draw(), HudList::Text));
        CHECK(b.n == 5);
        const float want = 0.5f * (fr.min.x + fr.max.x - bw), got = 0.5f * (b.x0 + b.x1);
        CHECK(std::fabs(got - want) < 3.0f);
        CHECK(b.y0 >= fr.min.y - 1.0f && b.y1 <= fr.max.y + 1.0f);
        CHECK(b.x0 > fr.min.x + 20.0f);
    }
    {  // left-justified variant: the field's left edge plus the 5-unit inset
        c->left_justified = true;
        const Bounds b = bounds(list_quads(f.draw(), HudList::Text));
        CHECK(b.n == 5 && std::fabs(b.x0 - (fr.min.x + 5.0f)) < 0.75f);
        c->left_justified = false;
    }
    {  // too wide: trailing characters are dropped until it fits, nothing is added
        clear_other_combos(*d, "IDC_TEST_COMBO_A");
        GuiControl* a = d->get("IDC_TEST_COMBO_A");
        a->items = {U"ABCDEFGHIJKLMNOPQRST"};
        a->selected = 0;
        float abw = 0.0f;
        const GuiRect ar = field_of(*d, "IDC_TEST_COMBO_A", &abw);
        const Bounds b = bounds(list_quads(f.draw(), HudList::Text));
        CHECK(b.n >= 1 && b.n < 20);
        CHECK(b.x1 <= ar.max.x - abw && b.x0 >= ar.min.x);
        a->items = {U"AB"};  // short text is untouched
        CHECK(bounds(list_quads(f.draw(), HudList::Text)).n == 2);
        a->items = {U"ABCDEFGHIJKLMNOPQRST"};
        a->left_justified = true;  // truncation also applies to the left-justified variant
        const Bounds lb = bounds(list_quads(f.draw(), HudList::Text));
        CHECK(lb.n >= 1 && lb.n < 20 && lb.x1 <= ar.max.x - abw);
    }
}

void test_tech_tree_arrows() {
    Fix f;
    InfoScreens is;
    is.init(f.gui);
    TechTreeInfo tt;
    tt.dialog = "IDD_TECH_TREE_EMPIRE";
    tt.item = [](std::string_view type, TechTreeItem& out) {
        out.icon = "i_tech.tga";
        out.state = type == "Locked_Unit" ? TechState::Locked : type == "Researched_Unit" ? TechState::Researched : TechState::Available;
        return true;
    };
    is.set_tech_tree(tt);
    CHECK(is.show_info(InfoPage::TechTree));
    const GuiDialog* d = f.gui.find("IDD_TECH_TREE_EMPIRE");
    CHECK(d != nullptr);
    if (!d) return;
    struct Want {
        const char* id;
        const char* tex;
    };
    for (const Want& w : {Want{"IDC_RIGHT_ARROW0", "i_tree_arrow_right.tga"}, Want{"IDC_RIGHT_ARROW21", "i_tree_arrow_right.tga"},
                          Want{"IDC_DRIGHT_ARROW3", "i_tree_arrow_2right.tga"}, Want{"IDC_RRIGHT_ARROW5", "i_tree_arrow_3right.tga"},
                          Want{"IDC_DOWN_ARROW7", "i_tree_arrow_down.tga"}}) {
        const GuiControl* c = d->get(w.id);
        CHECK(c && c->image == w.tex && c->tint == kWhite && c->visible);
    }
    // invisible arrows are left alone
    CHECK(d->get("IDC_RIGHT_ARROW99")->image.empty() && d->get("IDC_DOWN_ARROW8")->image.empty());
    // icon tints: locked 90 grey, available and researched white
    CHECK(d->get("IDC_TECHTREE_Locked_Unit")->tint == (Rgba8{90, 90, 90, 255}));
    CHECK(d->get("IDC_TECHTREE_Available_Unit")->tint == kWhite);
    CHECK(d->get("IDC_TECHTREE_Researched_Unit")->tint == kWhite);
    CHECK(d->get("IDC_TECHTREE_Locked_Unit")->image == "i_tech.tga");
    // the arrow is a quad over the control rectangle in the draw list (page set by the image resolver; here none ->
    // nothing is drawn, so only the control state is asserted above).
}

void test_battle_end_arrows() {
    Fix f;
    GameScreens gs;
    gs.init(f.gui);
    BattleEndInfo be;
    be.victory = true;
    CHECK(gs.show_battle_end(be));
    const GuiDialog* d = f.gui.find(dlg::kBattleEnd);
    CHECK(d != nullptr);
    if (!d) return;
    for (const char* id : {"IDC_RIGHT_ARROW1", "IDC_RIGHT_ARROW2"}) {
        const GuiControl* c = d->get(id);
        CHECK(c && c->visible && c->image == "i_tree_arrow_right.tga" && c->tint == kWhite);
    }
}

void test_fleet_dividers() {
    Fix f;
    InfoScreens is;
    is.init(f.gui);
    SummaryInfo sm;
    sm.fleets.push_back({"i_planet.tga", U"Kuat", {}, {}});
    sm.fleets.push_back({"i_planet.tga", U"Hoth", {}, {}});
    is.set_summary(sm);
    CHECK(is.show_info(InfoPage::SummaryFleets));
    const GuiDialog* d = f.gui.find(dlg::kSummaryFleets);
    CHECK(d != nullptr);
    if (!d) return;
    // rows 0 and 1 filled, row 2 empty: DIVIDERS0 (above row 1) shown, DIVIDERS1 (above the empty row 2) hidden
    const GuiControl* d0 = d->get("IDC_HEROES_DIVIDERS0");
    const GuiControl* d1 = d->get("IDC_HEROES_DIVIDERS1");
    CHECK(d0 && d0->visible && d0->image == "i_tree_arrow_right.tga" && d0->tint == kWhite);
    CHECK(d1 && !d1->visible);
    CHECK(!d->get("IDC_PLANET_ICON2")->visible);
    // a third row makes the second divider appear
    sm.fleets.push_back({"i_planet.tga", U"Endor", {}, {}});
    is.set_summary(sm);
    CHECK(is.show_info(InfoPage::SummaryFleets));
    d = f.gui.find(dlg::kSummaryFleets);
    CHECK(d && d->get("IDC_HEROES_DIVIDERS1")->visible && d->get("IDC_HEROES_DIVIDERS1")->image == "i_tree_arrow_right.tga");
}

// #319 t04 (GUIGadgetCustomImageClass +0x2a9 / vf15 0x1ebb60 [H]): the summary screens' planet icons carry the scanlines
// flag; while the cursor is on one, the Scanlines texture is tiled over it one texel per pixel, its V phase scrolling, and
// entering plays GUI_Common_Dialog_Button_Hilight.
void test_summary_scanlines() {
    Fix f;
    std::vector<std::string> sounds;
    f.gui.set_sfx_hook([&](std::string_view e, int32_t) { sounds.emplace_back(e); });
    InfoScreens is;
    is.init(f.gui);
    SummaryInfo sm;
    sm.fleets.push_back({"i_planet.tga", U"Kuat", {}, {}});
    is.set_summary(sm);
    CHECK(is.show_info(InfoPage::SummaryFleets));
    GuiDialog* d = f.gui.find(dlg::kSummaryFleets);
    CHECK(d != nullptr);
    if (!d) return;
    CHECK(d->get("IDC_PLANET_ICON0")->scanlines && !d->get("IDC_PLANET_NAME0")->scanlines);
    const GuiImage sl = f.gui.image("i_scan_lines.tga");
    auto scan_quads = [&](const HudDrawList& dl) {
        std::vector<HudQuad> out;
        for (const HudQuad& q : list_quads(dl, HudList::Alpha))
            if (q.page == sl.page && q.uv0.x >= sl.uv0.x - 1e-6f && q.uv1.x <= sl.uv1.x + 1e-6f && q.uv0.y >= sl.uv0.y - 1e-6f &&
                q.uv1.y <= sl.uv1.y + 1e-6f)
                out.push_back(q);
        return out;
    };
    auto move_to = [&](Vec2f p) {
        const Vec2f px = f.gui.canvas().canvas_to_pixel(p.x, p.y);
        InputFrame in;
        in.width = 1024;
        in.height = 768;
        in.mouse_x = static_cast<int32_t>(px.x);
        in.mouse_y = static_cast<int32_t>(px.y);
        RoutedInput ri;
        std::vector<GuiEvent> ev;
        f.gui.update(in, ri, f.now, ev);
    };
    const GuiRect r = d->control_rect(static_cast<size_t>(d->find("IDC_PLANET_ICON0")));
    CHECK(scan_quads(f.draw()).empty());  // cursor elsewhere: no scanlines
    sounds.clear();
    move_to({0.5f * (r.min.x + r.max.x), 0.5f * (r.min.y + r.max.y)});
    const auto hilights = static_cast<size_t>(std::count(sounds.begin(), sounds.end(), std::string("GUI_Common_Dialog_Button_Hilight")));
    const std::vector<HudQuad> qs = scan_quads(f.draw());
    const Bounds b = bounds(qs);
    std::printf("scanlines: %zu tiles over the %.1f x %.1f icon, bounds x %.1f..%.1f y %.1f..%.1f, hilight %zu\n", qs.size(),
                r.width(), r.height(), b.x0, b.x1, b.y0, b.y1, hilights);
    CHECK(!qs.empty() && hilights == 1);
    CHECK(std::fabs(b.x0 - r.min.x) < 1e-3f && std::fabs(b.x1 - r.max.x) < 1e-3f && std::fabs(b.y0 - r.min.y) < 1e-3f &&
          std::fabs(b.y1 - r.max.y) < 1e-3f);
    // one texel per pixel: a full tile is 16 pixels wide
    const float tile_w = 16.0f * f.gui.canvas().units_per_pixel_x;
    bool sized = true;
    for (const HudQuad& q : qs) sized = sized && q.max.x - q.min.x <= tile_w + 1e-3f;
    CHECK(sized);
    // the V phase moves with time
    f.now += 0.5;
    const std::vector<HudQuad> later = scan_quads(f.draw());
    CHECK(!later.empty() && std::fabs(later[0].uv0.y - qs[0].uv0.y) > 1e-6f);
    // leaving the icon: gone
    move_to({r.max.x + 50.0f, r.max.y + 50.0f});
    CHECK(scan_quads(f.draw()).empty());
}

// #1033: a key-binding field shorter than its font's line (retail's 15-unit EDITTEXT, Edit_Box Arial Unicode MS 9 pt) is drawn
// tall enough for the line between its borders, about its .rc centre, so the binding's text sits inside the field; a field
// already tall enough keeps its .rc size.
void test_edit_field_text_inside() {
    Fix f;
    GuiDialog* d = f.gui.open("IDD_KEYBOARD_OPTIONS_DIALOG");
    CHECK(d != nullptr);
    if (!d) return;
    const auto field_of_bg = [&](const HudDrawList& dl, float cy) {  // the Small_Frame_Background quad nearest cy
        Bounds best;
        float dist = 1e9f;
        for (HudList l : {HudList::Opaque, HudList::Alpha, HudList::Additive, HudList::Modulate})
            for (const HudQuad& q : list_quads(dl, l))
                if (std::fabs(q.uv0.x - 64.0f / 256.0f) < 1e-4f && std::fabs(0.5f * (q.min.y + q.max.y) - cy) < dist) {
                    dist = std::fabs(0.5f * (q.min.y + q.max.y) - cy);
                    best = bounds({q});
                }
        return best;
    };
    for (const char* id : {"IDC_EDIT_GROUP_1_SELECT", "IDC_TEST_TALL_EDIT"}) {
        for (const char* other : {"IDC_EDIT_GROUP_1_SELECT", "IDC_EDIT_GROUP_2_SELECT", "IDC_TEST_TALL_EDIT"})
            d->set_text(other, std::string_view(other) == id ? U"Ctrl + Q" : U"");
        d->get(id)->read_only = true;  // a key-capture field
        const GuiRect rc = d->control_rect(static_cast<size_t>(d->find(id)));
        const float cy = 0.5f * (rc.min.y + rc.max.y);
        const HudDrawList dl = f.draw();
        const Bounds field = field_of_bg(dl, cy);
        std::vector<HudQuad> mine;  // the field's own glyphs (not the row label's)
        for (const HudQuad& q : list_quads(dl, HudList::Text))
            if (q.min.x >= rc.min.x - 0.01f && q.max.x <= rc.max.x + 0.01f) mine.push_back(q);
        const Bounds text = bounds(mine);
        std::printf("edit %s: rc %.1f..%.1f, field %.1f..%.1f, text %.1f..%.1f\n", id, rc.min.y, rc.max.y, field.y0, field.y1, text.y0, text.y1);
        CHECK(field.n == 1 && text.n > 0);
        CHECK(std::fabs(0.5f * (field.y0 + field.y1) - cy) < 0.01f);  // about the .rc centre
        CHECK(text.y0 >= field.y0 + 3.0f - 0.01f && text.y1 <= field.y1 - 3.0f + 0.01f);  // between the borders
        if (std::string_view(id) == "IDC_TEST_TALL_EDIT") CHECK(std::fabs((field.y1 - field.y0) - rc.height()) < 0.01f);
    }
    // the grown fields of the 25-unit keyboard rows stay apart
    const GuiRect a = d->control_rect(static_cast<size_t>(d->find("IDC_EDIT_GROUP_1_SELECT")));
    d->set_text("IDC_EDIT_GROUP_2_SELECT", U"2");
    const HudDrawList dl = f.draw();
    const Bounds f1 = field_of_bg(dl, 0.5f * (a.min.y + a.max.y)), f2 = field_of_bg(dl, 0.5f * (a.min.y + a.max.y) - 25.0f);
    CHECK(f1.n == 1 && f2.n == 1 && f2.y1 < f1.y0);
}

// #1035: a horizontal slider has retail's Dial_Minus / Dial_Plus step buttons just inside its end caps (scaled to the drawn
// track), the thumb travels between them, and a press on one steps the value by one without a thumb drag or a release; the
// art follows the cursor (_Mouse_Over) and the press (_Pressed). A vertical slider gets none.
void test_slider_step_buttons() {
    Fix f;
    GuiDialog* d = f.gui.open("IDD_GAMEPLAY_OPTIONS_DIALOG");
    CHECK(d != nullptr);
    if (!d) return;
    const size_t si = static_cast<size_t>(d->find("IDC_GAME_SPEED_SLIDER"));
    d->set_range("IDC_GAME_SPEED_SLIDER", 0, 10);
    d->set_value("IDC_GAME_SPEED_SLIDER", 5);
    const GuiRect r = d->control_rect(si);
    const GuiManager::SliderParts p = f.gui.slider_parts(*d, si);
    const float s = r.height() / 24.0f;  // the 24-unit art scaled to the 14-unit control
    std::printf("slider: rc %.1f..%.1f x %.1f..%.1f, minus %.1f..%.1f, plus %.1f..%.1f, track %.1f..%.1f\n", r.min.x, r.max.x,
                r.min.y, r.max.y, p.minus.min.x, p.minus.max.x, p.plus.min.x, p.plus.max.x, p.track.min.x, p.track.max.x);
    CHECK(p.buttons);
    CHECK(std::fabs(p.minus.min.x - (r.min.x + 5.0f * s)) < 0.01f && std::fabs(p.minus.width() - 22.0f * s) < 0.01f);
    CHECK(std::fabs(p.plus.max.x - (r.max.x - 6.0f * s)) < 0.01f && std::fabs(p.plus.width() - 22.0f * s) < 0.01f);
    CHECK(std::fabs(p.minus.height() - r.height()) < 0.01f && std::fabs(p.plus.min.y - r.min.y) < 0.01f);
    CHECK(std::fabs(p.track.min.x - p.minus.max.x) < 0.01f && std::fabs(p.track.max.x - p.plus.min.x) < 0.01f);
    // #1092: the thumb keeps Dial_Tab's 45 x 21 shape, scaled with the track (the 24-unit art drawn 14 units high)
    {
        const GuiRect th = f.gui.slider_thumb(*d, si);
        std::printf("slider thumb: %.2f x %.2f\n", th.width(), th.height());
        CHECK(std::fabs(th.width() - 45.0f * s) < 0.01f && std::fabs(th.height() - 21.0f * s) < 0.01f);
        CHECK(std::fabs(0.5f * (th.min.y + th.max.y) - 0.5f * (r.min.y + r.max.y)) < 0.01f);
    }
    // the thumb stays on the track at both ends
    for (int32_t v : {0, 10}) {
        d->set_value("IDC_GAME_SPEED_SLIDER", v);
        const GuiRect th = f.gui.slider_thumb(*d, si);
        CHECK(th.min.x >= p.track.min.x - 0.01f && th.max.x <= p.track.max.x + 0.01f);
        CHECK(std::fabs(v == 0 ? th.min.x - p.track.min.x : th.max.x - p.track.max.x) < 0.01f);
    }
    d->set_value("IDC_GAME_SPEED_SLIDER", 5);
    // the drawn art: one quad per button, its state following the cursor and the press
    const auto uses = [&](const HudDrawList& dl, const char* tex, const GuiRect& at) {
        const GuiImage img = f.gui.image(tex);
        for (HudList l : {HudList::Opaque, HudList::Alpha, HudList::Additive, HudList::Modulate})
            for (const HudQuad& q : list_quads(dl, l))
                if (std::fabs(q.uv0.x - img.uv0.x) < 1e-5f && std::fabs(q.uv0.y - img.uv0.y) < 1e-5f &&
                    std::fabs(q.min.x - at.min.x) < 0.01f && std::fabs(q.max.x - at.max.x) < 0.01f)
                    return true;
        return false;
    };
    std::vector<GuiEvent> ev;
    InputRouter router;
    bool was = false;
    auto frame = [&](Vec2f at, bool down) {
        const Vec2f px = f.gui.canvas().canvas_to_pixel(at.x, at.y);
        InputFrame in;
        in.time = f.now;
        in.width = 1024;
        in.height = 768;
        in.mouse_x = static_cast<int32_t>(px.x);
        in.mouse_y = static_cast<int32_t>(px.y);
        const uint8_t lb = button_bit(Button::Left);
        in.buttons_down = down ? lb : 0;
        in.buttons_pressed = (down && !was) ? lb : 0;
        in.buttons_released = (!down && was) ? lb : 0;
        was = down;
        RouteHooks hooks;
        f.gui.install(hooks);
        RoutedInput ri;
        router.route(in, hooks, ri);
        ev.clear();
        f.gui.update(in, ri, f.now, ev);
        f.now += 0.05;
    };
    const auto centre = [](const GuiRect& g) { return Vec2f{0.5f * (g.min.x + g.max.x), 0.5f * (g.min.y + g.max.y)}; };
    frame({r.min.x - 40.0f, r.max.y + 40.0f}, false);
    HudDrawList dl = f.draw();
    CHECK(uses(dl, "i_dial_minus.tga", p.minus) && uses(dl, "i_dial_plus.tga", p.plus));
    frame(centre(p.plus), false);
    dl = f.draw();
    CHECK(uses(dl, "i_dial_plus_over.tga", p.plus) && uses(dl, "i_dial_minus.tga", p.minus));
    frame(centre(p.plus), true);  // press on plus: one step up, no drag
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 6);
    dl = f.draw();
    CHECK(uses(dl, "i_dial_plus_pressed.tga", p.plus));
    frame(centre(p.track), true);  // held and moved onto the track: no drag follows
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 6);
    frame(centre(p.track), false);
    bool released = false;
    for (const GuiEvent& e : ev) released = released || e.kind == GuiEvent::Kind::SliderReleased;
    CHECK(!released && d->get("IDC_GAME_SPEED_SLIDER")->value == 6);
    frame(centre(p.minus), false);
    frame(centre(p.minus), true);  // press on minus: one step down
    frame(centre(p.minus), false);
    frame(centre(p.minus), true);
    frame(centre(p.minus), false);
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 4);
    d->set_value("IDC_GAME_SPEED_SLIDER", 0);  // clamped at the ends
    frame(centre(p.minus), true);
    frame(centre(p.minus), false);
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 0);
    // #1616: one click either side of normal speed and a drag back to the midpoint.
    d->set_range("IDC_GAME_SPEED_SLIDER", 0, 4);
    d->set_value("IDC_GAME_SPEED_SLIDER", 2);
    frame(centre(p.minus), true);
    frame(centre(p.minus), false);
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 1);
    for (int i = 0; i < 2; ++i) {
        frame(centre(p.plus), true);
        frame(centre(p.plus), false);
    }
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 3);
    frame(centre(f.gui.slider_thumb(*d, si)), true);
    frame(centre(p.track), true);
    frame(centre(p.track), false);
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 2);
    // a vertical slider: no buttons
    CHECK(!f.gui.slider_parts(*d, static_cast<size_t>(d->find("IDC_TEST_VERT_SLIDER"))).buttons);
}

// #1092: StarWarsG.exe's gadget font keys name Check_Box and Radio_Button apart from Push_Button (the string table
// L_Text / R_Text / C_Text / Push_Button / Radio_Button / Check_Box ... [H]); GUIDialogs.xml defines neither, so check and
// radio captions take Global_Default (EmpireAtWar-Medium 7, 195,171,2: retail's dim yellow labels) unless the data adds one.
void test_check_radio_caption_font() {
    const char* xml = R"(<GUIDialogs><Fonts><Default>
  <Global_Default><Name>EmpireAtWar-Medium</Name><Size>7</Size><Top_Color>195,171,2,255</Top_Color><Bottom_Color>195,171,2,255</Bottom_Color></Global_Default>
  <Push_Button><Name>EmpireAtWar-Bold</Name><Size>8</Size><Top_Color>253,248,212,255</Top_Color><Bottom_Color>253,248,212,255</Bottom_Color></Push_Button>
</Default></Fonts></GUIDialogs>)";
    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(xml), "GUIDialogs.xml");
    GuiSkin skin;
    CHECK(skin.parse(doc.root()));
    const Rgba8 yellow{195, 171, 2, 255}, cream{253, 248, 212, 255};
    for (GuiGadgetType t : {GuiGadgetType::CheckBox, GuiGadgetType::RadioButton}) {
        const GuiFontSpec& f = skin.font("IDD_GAMEPLAY_OPTIONS_DIALOG", "IDC_AUTO_RESOLVE", t, TextAlign::Left);
        CHECK(f.top == yellow && f.face == "EmpireAtWar-Medium" && f.size == 7.0f);
    }
    CHECK(skin.font("IDD_GAMEPLAY_OPTIONS_DIALOG", "IDC_OK", GuiGadgetType::PushButton, TextAlign::Center).top == cream);
    CHECK(gadget_font_key(GuiGadgetType::CheckBox, TextAlign::Left) == "CHECK_BOX" &&
          gadget_font_key(GuiGadgetType::RadioButton, TextAlign::Left) == "RADIO_BUTTON");
    // a Check_Box entry in the data is used
    const char* xml2 = R"(<GUIDialogs><Fonts><Default>
  <Global_Default><Name>EmpireAtWar-Medium</Name><Size>7</Size></Global_Default>
  <Check_Box><Name>Arial</Name><Size>9</Size><Top_Color>1,2,3,255</Top_Color></Check_Box>
</Default></Fonts></GUIDialogs>)";
    const data::XmlDocument doc2 = data::XmlDocument::parse(std::string_view(xml2), "GUIDialogs.xml");
    GuiSkin skin2;
    CHECK(skin2.parse(doc2.root()));
    CHECK(skin2.font("D", "C", GuiGadgetType::CheckBox, TextAlign::Left).top == (Rgba8{1, 2, 3, 255}));
}

// #1545: at 16:9 (3840 x 2160) the slider thumb stretches horizontally with the dialog (matching retail's widescreen
// dialog stretch), holding a step arrow auto-repeats without triggering a thumb drag or release, and dragging the thumb
// maps across its travel range to exact 0 and 100.
void test_slider_widescreen_and_repeat() {
    Fix f;
    f.gui.resize(3840, 2160);
    GuiDialog* d = f.gui.open("IDD_GAMEPLAY_OPTIONS_DIALOG");
    CHECK(d != nullptr);
    if (!d) return;
    const size_t si = static_cast<size_t>(d->find("IDC_GAME_SPEED_SLIDER"));
    d->set_range("IDC_GAME_SPEED_SLIDER", 0, 100);
    d->set_value("IDC_GAME_SPEED_SLIDER", 100);
    const GuiRect r = d->control_rect(si);
    const GuiManager::SliderParts p = f.gui.slider_parts(*d, si);
    const float s = r.height() / 24.0f;
    const float sx = d->stretch_x();
    CHECK(std::fabs(sx - 4.0f / 3.0f) < 0.01f);
    const GuiRect th = f.gui.slider_thumb(*d, si);
    CHECK(std::fabs(th.width() - 45.0f * s * sx) < 0.02f && std::fabs(th.height() - 21.0f * s) < 0.01f);
    CHECK(std::fabs(th.max.x - p.track.max.x) < 0.01f);
    std::vector<GuiEvent> ev;
    InputRouter router;
    bool was = false;
    auto frame = [&](Vec2f at, bool down, double dt = 0.05) {
        const Vec2f px = f.gui.canvas().canvas_to_pixel(at.x, at.y);
        InputFrame in;
        in.time = f.now;
        in.width = 3840;
        in.height = 2160;
        in.mouse_x = static_cast<int32_t>(px.x);
        in.mouse_y = static_cast<int32_t>(px.y);
        const uint8_t lb = button_bit(Button::Left);
        in.buttons_down = down ? lb : 0;
        in.buttons_pressed = (down && !was) ? lb : 0;
        in.buttons_released = (!down && was) ? lb : 0;
        was = down;
        RouteHooks hooks;
        f.gui.install(hooks);
        RoutedInput ri;
        router.route(in, hooks, ri);
        ev.clear();
        f.gui.update(in, ri, f.now, ev);
        f.now += dt;
    };
    const auto centre = [](const GuiRect& g) { return Vec2f{0.5f * (g.min.x + g.max.x), 0.5f * (g.min.y + g.max.y)}; };
    // Press and hold minus: steps once immediately, then repeats after scroll_delay while held on the button.
    frame(centre(p.minus), false);
    frame(centre(p.minus), true, 0.45);
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 99);
    for (int k = 0; k < 5; ++k) frame(centre(p.minus), true, 0.10);
    const int32_t after_hold = d->get("IDC_GAME_SPEED_SLIDER")->value;
    CHECK(after_hold < 97);
    frame(centre(p.minus), false);
    bool released = false;
    for (const GuiEvent& e : ev) released = released || e.kind == GuiEvent::Kind::SliderReleased;
    CHECK(!released);
    // Drag thumb from its current position all the way to the left end (exact 0) and right end (exact 100).
    const GuiRect cur = f.gui.slider_thumb(*d, si);
    frame(centre(cur), false);
    frame(centre(cur), true);
    frame({p.track.min.x + 0.5f * cur.width(), centre(cur).y}, true);
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 0);
    frame({p.track.max.x - 0.5f * cur.width(), centre(cur).y}, true);
    CHECK(d->get("IDC_GAME_SPEED_SLIDER")->value == 100);
    frame({p.track.max.x - 0.5f * cur.width(), centre(cur).y}, false);
    released = false;
    for (const GuiEvent& e : ev) released = released || e.kind == GuiEvent::Kind::SliderReleased;
    CHECK(released);
}

// #1546: a ListBox with WS_VSCROLL reserves its vertical scroll-bar column on the right even when the scroll bar is
// hidden (1 item). In TR's IDD_SELECT_TUTORIAL_DIALOG (list x=31 w=628, groupbox x=32 w=601, scroll width 26), the
// list frame's right edge aligns with the description groupbox and Start Game button at both 4:3 and 3840 x 2160.
void test_listbox_vscroll_frame_align() {
    const std::pair<uint32_t, uint32_t> sizes[2] = {{1024u, 768u}, {3840u, 2160u}};
    for (const auto& [w, h] : sizes) {
        Fix f;
        f.gui.resize(w, h);
        GuiDialog* d = f.gui.open("IDD_SELECT_TUTORIAL_DIALOG");
        CHECK(d != nullptr);
        if (!d) continue;
        d->set_items("IDC_STAGING_MAP_LIST", {U"Galactic Conquest Selection Menu"}, 0);
        const size_t li = static_cast<size_t>(d->find("IDC_STAGING_MAP_LIST"));
        const size_t bi = static_cast<size_t>(d->find("IDC_PLAY_BUTTON"));
        const GuiRect list_rc = d->control_rect(li);
        const GuiRect btn_rc = d->control_rect(bi);
        const HudDrawList dl = f.draw();
        const GuiImage bg = f.gui.image("i_field_bg.tga");
        float drawn_right = -1e9f;
        for (HudList l : {HudList::Opaque, HudList::Alpha, HudList::Additive, HudList::Modulate})
            for (const HudQuad& q : list_quads(dl, l))
                if (std::fabs(q.uv0.x - bg.uv0.x) < 1e-5f && std::fabs(q.uv0.y - bg.uv0.y) < 1e-5f &&
                    std::fabs(q.min.x - list_rc.min.x) < 0.05f)
                    drawn_right = std::max(drawn_right, q.max.x);
        CHECK(std::fabs(drawn_right - btn_rc.max.x) < 0.05f);
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_ui_colour_arrows_tests") {
    test_colour_combo_text();
    test_list_box_colours();
    test_list_box_long_row();
    test_combo_field_text();
    test_tech_tree_arrows();
    test_battle_end_arrows();
    test_fleet_dividers();
    test_summary_scanlines();
    test_edit_field_text_inside();
    test_slider_step_buttons();
    test_check_radio_caption_font();
    test_slider_widescreen_and_repeat();
    test_listbox_vscroll_frame_align();
    if (g_fail) {
        std::printf("alamo_ui_colour_arrows_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_ui_colour_arrows_tests: all passed\n");
    return 0;
}
