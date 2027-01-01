// test_gui_skirmish_maps (p4ui t06 + p4uim, p4uia, p4uis; legacy docs/re/UI.md sections 9 and 3.7.1): the skirmish staging screen in
// FrontEnd on a fake provider: Official / Custom tabs, the Land / Space game type list filtering the rows (a first opening is
// on Land, the type selected last is remembered at once), row text ("(N) name", missing key, file-name fallback with the
// 22 + "..." cut), order (row text case-insensitively, ties by map id), the initial selection (the map selected last for the
// game type, else Kuat on Space, else row 0), the map remembered on every selection change, that Start sends the selected
// row's map id through the filtered / sorted view, the preview image with the numbered start markers, the hidden description
// box and the colour combos (items, default = slot index, the slot-order clash rule, colours carried in StartSkirmish).
// the third game type, Capture Control Points (game type rows Land, Space, Control as retail lists them, land maps with the CONTROL tag only, the land
// map memory shared with Land, game type 4 in StartSkirmish). Data-free.
#include "test_gui_screens_common.hpp"

#include "alamo/data/game_database.hpp"  // CampaignDef

namespace test_gui_screens_t {

namespace {

constexpr const char* kSkirmishRc = R"RC(
IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG DIALOGEX 0, 0, 400, 300
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    PUSHBUTTON      "x",IDC_NEW_CAMPAIGN_BUTTON,10,10,100,20
    PUSHBUTTON      "x",IDC_CUSTOM_CAMPAIGN_BUTTON,10,40,100,20
    PUSHBUTTON      "x",IDC_SKIRMISH_GAMES_BUTTON,10,70,100,20
    PUSHBUTTON      "x",IDC_BACK_BUTTON_MAIN,10,100,100,20
END

IDD_SKIRMISH_STAGING_DIALOG DIALOGEX 0, 0, 620, 441
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    PUSHBUTTON      "x",IDC_CANCEL_BUTTON,19,398,190,24
    PUSHBUTTON      "x",IDC_SKIRMISH_START_GAME_BUTTON,405,398,190,24
    PUSHBUTTON      "x",IDC_SELECT_OFFICIAL_MAPS,18,40,100,20
    PUSHBUTTON      "x",IDC_SELECT_CUSTOM_MAPS,130,40,100,20
    LISTBOX         IDC_STAGING_MAP_LIST,18,68,380,327,LBS_SORT | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    LISTBOX         IDC_GAME_TYPE_LIST,240,10,150,40,LBS_SORT | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    CONTROL         "Custom2",IDC_IMAGE,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,410,68,100,100
    LTEXT           "",IDC_SCENARIO_DESCRIPTION_TEXT_BOX,410,180,100,80
    COMBOBOX        IDC_PLAYER_COLOR_0,520,68,75,216,CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_COLOR_1,520,100,75,216,CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_COLOR_2,520,132,75,216,CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_0,410,300,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_1,410,320,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_2,410,340,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_FACTION_0,300,300,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_FACTION_1,300,320,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_FACTION_2,300,340,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_3,410,348,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_4,410,356,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_5,410,364,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_6,410,372,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_NAME_7,410,380,100,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_0,250,300,40,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_1,250,310,40,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_2,250,320,40,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_3,250,330,40,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_4,250,340,40,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_5,250,350,40,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_6,250,360,40,128,CBS_DROPDOWNLIST | WS_TABSTOP
    COMBOBOX        IDC_PLAYER_TEAM_7,250,370,40,128,CBS_DROPDOWNLIST | WS_TABSTOP
    PUSHBUTTON      "x",IDC_SELECT_OPTIONS,240,398,150,24
END

IDD_INTERNET_STAGING_DIALOG_ADVANCED_SKIRMISH_OPTIONS DIALOGEX 0, 0, 598, 377
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    PUSHBUTTON      "x",IDC_CANCEL_BUTTON,24,333,160,24
    PUSHBUTTON      "x",IDC_BUTTON_ACCEPT,410,333,160,24
    CONTROL         "",IDC_SKIRMISH_CREDITS_SLIDER,"msctls_trackbar32",TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,134,202,322,14
    LTEXT           "0",IDC_SKIRMISH_CREDITS_VALUE,465,204,87,18
    PUSHBUTTON      "x",IDC_DEFAULTS_BUTTON,217,333,160,24
    CONTROL         "x",IDC_ALLOW_HEROES,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,37,54,329,16
    CONTROL         "x",IDC_ALLOW_STARTING_UNIT_PURCHASE,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,37,85,329,16
    CONTROL         "x",IDC_ALLOW_SUPER_WEAPONS,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,37,114,329,16
    CONTROL         "x",IDC_PRE_BUILT_BASE,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,37,145,329,16
    COMBOBOX        IDC_WIN_CONDITION_COMBO,134,261,322,95,CBS_DROPDOWN | CBS_SORT | WS_VSCROLL | WS_TABSTOP
END
)RC";
constexpr const char* kSkirmishOptions = "IDD_INTERNET_STAGING_DIALOG_ADVANCED_SKIRMISH_OPTIONS";

constexpr const char* kSingle = "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG";
constexpr const char* kStaging = "IDD_SKIRMISH_STAGING_DIALOG";

SkirmishMapInfo map_row(std::string id, std::string key, uint32_t players, bool space, bool custom, std::u32string label = {},
                        bool control = false) {
    SkirmishMapInfo m;
    m.control = control;
    m.map = std::move(id);
    m.name_key = std::move(key);
    m.players = players;
    m.max_players = players ? players : 2;
    m.space = space;
    m.custom = custom;
    m.label = std::move(label);
    return m;
}

std::vector<std::u32string> items_of(const GuiManager& gui) {
    const GuiDialog* d = gui.find(kStaging);
    const GuiControl* l = d ? d->get("IDC_STAGING_MAP_LIST") : nullptr;
    return l ? l->items : std::vector<std::u32string>{};
}
int32_t selected_of(const GuiManager& gui) {
    const GuiDialog* d = gui.find(kStaging);
    const GuiControl* l = d ? d->get("IDC_STAGING_MAP_LIST") : nullptr;
    return l ? l->selected : -2;
}

// A 9-colour palette whose entry i is (10 * (i + 1), 0, 0).
std::vector<Rgba8> palette9() {
    std::vector<Rgba8> p;
    for (uint8_t i = 0; i < 9; ++i) p.push_back({static_cast<uint8_t>(10 * (i + 1)), 0, 0, 255});
    return p;
}

struct Rig {
    Env env;
    FrontEnd fe;
    std::vector<SkirmishMapInfo> maps;
    std::vector<MenuAction> acts;
    std::vector<std::string> previews_asked;  // map ids the preview provider was called with
    explicit Rig(std::vector<SkirmishMapInfo> m, bool palette = true, bool preview = true,
                 const std::function<void(MenuProviders&)>& extra = {})
        : maps(std::move(m)) {
        env.script.merge(kSkirmishRc);
        env.text.add("TEXT_MAP_NAME_KUAT", u"Kuat");
        env.text.add("TEXT_MAP_NAME_ALPHA", u"Alpha");
        env.text.add("TEXT_MAP_NAME_ENDOR", u"Endor");
        env.text.add("TEXT_GAME_TYPE_TEAM_LAND", u"Ground Battle");
        env.text.add("TEXT_GAME_TYPE_TEAM_SPACE", u"Space Battle");
        env.text.add("TEXT_GAME_TYPE_CAPTURE_CONTROL_POINTS", u"Capture Control Points");
        env.text.add("TEXT_GAME_DESCRIPTION_TEAM_LAND", u"Land desc");
        env.text.add("TEXT_GAME_DESCRIPTION_TEAM_SPACE", u"Space desc");
        MenuProviders p;
        p.skirmish_maps = [this] { return maps; };
        if (palette) p.player_colors = palette9;
        if (preview)
            p.skirmish_preview = [this](const SkirmishMapInfo& m) {
                previews_asked.push_back(m.map);
                SkirmishPreview pv;
                pv.texture = "tex:" + m.map;
                pv.starts = {{0.25f, 0.5f}, {0.75f, 0.5f}, {0.5f, 0.1f}};
                return pv;
            };
        if (extra) extra(p);
        fe.init(env.gui, {}, p);
    }
    void game_type(bool space) { set_type(space ? kSkirmishGameSpace : kSkirmishGameLand); }
    void set_type(int32_t type) {  // selects the row of `type` (rows in game type order, #1117)
        const int32_t row = fe.skirmish_game_type_row(type);
        env.gui.find(kStaging)->set_selected("IDC_GAME_TYPE_LIST", row);
        fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kStaging, "IDC_GAME_TYPE_LIST", row)}, InputFrame{}, acts);
    }
    void colour(int32_t slot, int32_t value) {
        const std::string id = "IDC_PLAYER_COLOR_" + std::to_string(slot);
        env.gui.find(kStaging)->set_selected(id, value);
        fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kStaging, id, value)}, InputFrame{}, acts);
    }
    const GuiControl* control(const char* id) const { return env.gui.find(kStaging)->get(id); }
    void click(const char* dialog, const char* control) {
        fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, dialog, control)}, InputFrame{}, acts);
    }
    void open_staging() {
        env.gui.close_all();
        env.gui.open(kSingle);
        click(kSingle, "IDC_SKIRMISH_GAMES_BUTTON");
    }
    void select(int32_t row) {
        env.gui.find(kStaging)->set_selected("IDC_STAGING_MAP_LIST", row);
        fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kStaging, "IDC_STAGING_MAP_LIST", row)}, InputFrame{}, acts);
    }
    // Start; returns the map id sent ("" = nothing sent).
    std::string start() {
        acts.clear();
        click(kStaging, "IDC_SKIRMISH_START_GAME_BUTTON");
        return acts.size() == 1 && acts[0].kind == MenuAction::Kind::StartSkirmish ? acts[0].map : std::string();
    }
};

}  // namespace

void test_skirmish_maps() {
    const std::string kLong = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";  // 26 characters: cut to 22 + "..."
    const std::string k25 = "A234567890123456789012345";   // 25 characters: kept whole
    Rig rig({
        map_row("_MP_LAND_ENDOR", "TEXT_MAP_NAME_ENDOR", 4, false, false),
        map_row("_MP_LAND_ALPHA", "TEXT_MAP_NAME_ALPHA", 2, false, false),
        map_row("_MP_SPACE_KUAT", "TEXT_MAP_NAME_KUAT", 4, true, false),
        map_row("_MP_SPACE_ABC", "TEXT_NO_SUCH_KEY", 2, true, false),  // a key without text: the raw key
        map_row("DATA\\CUSTOMMAPS\\My Very Long Custom Map Name.TED", "", 2, false, true),
        map_row("SHORT_NAME", "", 2, false, true),
        map_row("Data/Art/Maps/Short_Two.ted", "", 2, false, true),  // directory and extension dropped
        map_row("DATA\\CUSTOMMAPS\\CSPACE.TED", "", 2, true, true),
        map_row("_MP_LAND_LABELED", "", 2, false, false, U"Zed Label"),  // a provider label wins
        map_row(kLong, "", 2, false, false),
        map_row(k25, "", 2, false, false),
        map_row("_MP_LAND_TWIN_B", "", 2, false, false, U"Twin"),  // equal row text: ordered by map id
        map_row("_MP_LAND_TWIN_A", "", 2, false, false, U"Twin"),
    });
    rig.open_staging();
    CHECK(rig.fe.top() == kStaging);
    const GuiDialog* d = rig.env.gui.find(kStaging);
    CHECK(d && d->get("IDC_SELECT_OFFICIAL_MAPS")->visible && d->get("IDC_SELECT_CUSTOM_MAPS")->visible);

    // The game type list (t01): Land, Space and Capture Control Points from the text database, in that order whatever the
    // text (#1117: retail lists Land, Space, Land Control; the list gadget ignores LBS_SORT, as the GC map list shows);
    // a first opening is on Land (legacy docs/re/UI.md 9.7).
    CHECK(rig.control("IDC_GAME_TYPE_LIST")->items ==
          (std::vector<std::u32string>{U"Ground Battle", U"Space Battle", U"Capture Control Points"}));
    CHECK(rig.fe.skirmish_game_type_row(kSkirmishGameLand) == 0 && rig.fe.skirmish_game_type_row(kSkirmishGameSpace) == 1 &&
          rig.fe.skirmish_game_type_row(kSkirmishGameControl) == 2 && rig.fe.skirmish_game_type_row(1) == -1);
    CHECK(!rig.fe.skirmish_space_type() && rig.fe.skirmish_game_type() == kSkirmishGameLand && rig.control("IDC_GAME_TYPE_LIST")->selected == 0);

    // Official tab on open, Land type: the land maps by row text; "(N) " + the localised name.
    const std::vector<std::u32string> official_space = {U"(2) TEXT_NO_SUCH_KEY", U"(4) Kuat"};
    const std::vector<std::u32string> official_land = {U"(2) Alpha", U"(4) Endor", U"A234567890123456789012345",
                                                       U"ABCDEFGHIJKLMNOPQRSTUV...", U"Twin", U"Twin", U"Zed Label"};
    CHECK(!rig.fe.skirmish_custom_tab());
    CHECK(items_of(rig.env.gui) == official_land);
    // Initial selection: nothing remembered for Land, so row 0.
    CHECK(selected_of(rig.env.gui) == 0);
    CHECK(rig.fe.skirmish_map_row("_MP_LAND_ENDOR") == 1 && rig.fe.skirmish_map_row("_MP_SPACE_KUAT") == -1 && rig.fe.skirmish_map_row(kLong) == 3);
    CHECK(rig.start() == "_MP_LAND_ALPHA");
    // Every row maps back to its own map id (row order is not the provider order), through the sorted view.
    const char* const ids[7] = {"_MP_LAND_ALPHA", "_MP_LAND_ENDOR", "A234567890123456789012345", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "_MP_LAND_TWIN_A",
                                "_MP_LAND_TWIN_B", "_MP_LAND_LABELED"};
    for (int32_t r = 0; r < 7; ++r) {
        rig.select(r);
        CHECK(rig.start() == ids[r]);
    }
    // The same event again changes nothing (no refill: the selection stays on the last row).
    rig.game_type(false);
    CHECK(selected_of(rig.env.gui) == 6);

    // Space type: only the space maps; nothing remembered for Space yet, so row 0 (legacy docs/re/UI.md 9.7; no map by name).
    rig.game_type(true);
    CHECK(rig.fe.skirmish_space_type() && items_of(rig.env.gui) == official_space && selected_of(rig.env.gui) == 0);
    CHECK(rig.fe.skirmish_map_row("_mp_space_kuat") == 1 && rig.fe.skirmish_map_row("_MP_LAND_ENDOR") == -1 && rig.fe.skirmish_map_row("nope") == -1);
    CHECK(rig.start() == "_MP_SPACE_ABC");

    // legacy docs/re/UI.md 9.5: the map follows the list selection, not Start. Pick a row on each type without starting; after switching away
    // and back the row picked is selected again.
    rig.select(0);  // Space: ABC
    rig.game_type(false);
    CHECK(items_of(rig.env.gui) == official_land && selected_of(rig.env.gui) == 6);
    rig.select(4);  // Land: Twin A
    rig.game_type(true);
    CHECK(items_of(rig.env.gui) == official_space && selected_of(rig.env.gui) == 0);
    rig.game_type(false);
    CHECK(selected_of(rig.env.gui) == 4 && rig.start() == "_MP_LAND_TWIN_A");

    // Custom tab (Land type): a click switches and refills; only the custom land maps; the file name fallback. The remembered
    // Land map is an official one, not listed here: row 0, which becomes the remembered map.
    rig.click(kStaging, "IDC_SELECT_CUSTOM_MAPS");
    CHECK(rig.fe.skirmish_custom_tab() && !rig.fe.skirmish_space_type());
    const std::vector<std::u32string> custom_land = {U"My Very Long Custom Ma...", U"SHORT_NAME", U"Short_Two"};
    CHECK(items_of(rig.env.gui) == custom_land);
    CHECK(selected_of(rig.env.gui) == 0);
    CHECK(rig.start() == "DATA\\CUSTOMMAPS\\My Very Long Custom Map Name.TED");
    rig.select(2);
    CHECK(rig.start() == "Data/Art/Maps/Short_Two.ted");
    CHECK(rig.fe.skirmish_map_row("Data/Art/Maps/Short_Two.ted") == 2 && rig.fe.skirmish_map_row("_MP_LAND_ENDOR") == -1);
    // Space type on the Custom tab: the one custom space map.
    rig.game_type(true);
    CHECK(items_of(rig.env.gui) == (std::vector<std::u32string>{U"CSPACE"}) && selected_of(rig.env.gui) == 0);
    CHECK(rig.start() == "DATA\\CUSTOMMAPS\\CSPACE.TED");
    // Back to Official: Space's remembered map is the custom one, not listed here, so row 0 (which is remembered then).
    rig.click(kStaging, "IDC_SELECT_OFFICIAL_MAPS");
    CHECK(!rig.fe.skirmish_custom_tab() && items_of(rig.env.gui) == official_space && selected_of(rig.env.gui) == 0);

    // Closing and reopening the dialog: the Official tab again, on the game type selected last (Space), with its remembered map.
    rig.click(kStaging, "IDC_CANCEL_BUTTON");
    CHECK(rig.fe.top() == kSingle);
    rig.click(kSingle, "IDC_SKIRMISH_GAMES_BUTTON");
    CHECK(rig.fe.top() == kStaging && !rig.fe.skirmish_custom_tab() && rig.fe.skirmish_space_type() && items_of(rig.env.gui) == official_space &&
          selected_of(rig.env.gui) == 0);
    CHECK(rig.control("IDC_GAME_TYPE_LIST")->selected == 1);
    rig.select(0);
    // The type is remembered when it is selected, not when a game is started: switch to Land and leave without Start.
    rig.game_type(false);
    CHECK(items_of(rig.env.gui) == official_land && selected_of(rig.env.gui) == 0);  // Land's remembered map was a custom one: row 0
    rig.select(6);
    rig.click(kStaging, "IDC_CANCEL_BUTTON");
    rig.click(kSingle, "IDC_SKIRMISH_GAMES_BUTTON");
    CHECK(!rig.fe.skirmish_space_type() && selected_of(rig.env.gui) == 6 && rig.control("IDC_GAME_TYPE_LIST")->selected == 0);  // Land again
    CHECK(rig.start() == "_MP_LAND_LABELED");
    rig.game_type(true);
    CHECK(selected_of(rig.env.gui) == 0);  // Space's remembered ABC

    // A fresh list opens on Land (no official land maps here); switching to Space without Kuat gives row 0; custom maps are not
    // shown on the Official tab and vice versa.
    Rig plain({map_row("_MP_SPACE_B", "", 2, true, false), map_row("_MP_SPACE_A", "", 2, true, false), map_row("MY_CUSTOM", "", 2, false, true)});
    plain.open_staging();
    CHECK(!plain.fe.skirmish_space_type() && items_of(plain.env.gui).empty() && selected_of(plain.env.gui) == -1 && plain.start().empty());
    plain.game_type(true);
    CHECK(items_of(plain.env.gui) == (std::vector<std::u32string>{U"_MP_SPACE_A", U"_MP_SPACE_B"}) && selected_of(plain.env.gui) == 0);
    CHECK(plain.start() == "_MP_SPACE_A");
    plain.click(kStaging, "IDC_SELECT_CUSTOM_MAPS");
    CHECK(items_of(plain.env.gui).empty() && selected_of(plain.env.gui) == -1 && plain.start().empty());  // the custom map is a land map
    plain.game_type(false);
    CHECK(items_of(plain.env.gui) == (std::vector<std::u32string>{U"MY_CUSTOM"}) && plain.start() == "MY_CUSTOM");

    // A tab / type without maps: empty list, nothing selected, Start sends nothing, no preview, no description.
    Rig none({map_row("_MP_LAND_ONLY", "", 2, false, false)});
    none.open_staging();
    CHECK(items_of(none.env.gui).size() == 1 && selected_of(none.env.gui) == 0 && none.previews_asked.size() == 1);
    none.previews_asked.clear();
    none.game_type(true);
    CHECK(items_of(none.env.gui).empty() && selected_of(none.env.gui) == -1 && none.start().empty());
    CHECK(none.control("IDC_IMAGE")->image.empty() && none.control("IDC_IMAGE")->markers.empty() &&
          none.control("IDC_SCENARIO_DESCRIPTION_TEXT_BOX")->text.empty() && none.previews_asked.empty());
    Rig empty(std::vector<SkirmishMapInfo>{});
    empty.open_staging();
    CHECK(items_of(empty.env.gui).empty() && selected_of(empty.env.gui) == -1 && empty.start().empty());
}

// ccpgt t02 (legacy docs/re/UI.md 9.4 / 9.7): Capture Control Points lists only the land maps with the CONTROL tag (never a space map, on either
// tab), shares the remembered land map with Land (retail's one LastInternetMapLand key), is remembered as the type on reopening,
// and Start sends game type 4; Land and Space send 2 and 3.
void test_skirmish_control_points() {
    Rig rig({map_row("_MP_LAND_ALPHA", "TEXT_MAP_NAME_ALPHA", 2, false, false, {}, true),
             map_row("_MP_LAND_ENDOR", "TEXT_MAP_NAME_ENDOR", 4, false, false),  // no CONTROL tag
             map_row("_MP_LAND_TWIN_A", "", 2, false, false, U"Twin", true),
             map_row("_MP_SPACE_KUAT", "TEXT_MAP_NAME_KUAT", 4, true, false, {}, true),  // a space map is never listed under type 4
             map_row("MY_CONTROL", "", 2, false, true, {}, true), map_row("MY_PLAIN", "", 2, false, true)});
    rig.open_staging();
    auto start_type = [&] {
        rig.acts.clear();
        rig.click(kStaging, "IDC_SKIRMISH_START_GAME_BUTTON");
        return rig.acts.size() == 1 ? rig.acts[0].game_type : -1;
    };
    CHECK(rig.fe.skirmish_game_type() == kSkirmishGameLand && items_of(rig.env.gui).size() == 3 && start_type() == kSkirmishGameLand);
    rig.select(2);  // Land: Twin A (remembered for the land key)
    rig.set_type(kSkirmishGameControl);
    CHECK(rig.fe.skirmish_game_type() == kSkirmishGameControl && !rig.fe.skirmish_space_type());
    CHECK(rig.control("IDC_GAME_TYPE_LIST")->selected == 2);
    CHECK(items_of(rig.env.gui) == (std::vector<std::u32string>{U"(2) Alpha", U"Twin"}) && selected_of(rig.env.gui) == 1);
    CHECK(rig.start() == "_MP_LAND_TWIN_A" && start_type() == kSkirmishGameControl);
    rig.select(0);  // Alpha: the land key now holds Alpha, so Land selects it too
    rig.game_type(false);
    CHECK(selected_of(rig.env.gui) == 0 && rig.start() == "_MP_LAND_ALPHA" && start_type() == kSkirmishGameLand);
    rig.select(1);  // Endor (no CONTROL tag): not listed under type 4, so row 0 there, which becomes the land map
    rig.set_type(kSkirmishGameControl);
    CHECK(selected_of(rig.env.gui) == 0 && rig.start() == "_MP_LAND_ALPHA");
    rig.game_type(true);
    CHECK(items_of(rig.env.gui) == (std::vector<std::u32string>{U"(4) Kuat"}) && start_type() == kSkirmishGameSpace);
    rig.set_type(kSkirmishGameControl);
    // Custom tab: only the custom land map with the tag.
    rig.click(kStaging, "IDC_SELECT_CUSTOM_MAPS");
    CHECK(items_of(rig.env.gui) == (std::vector<std::u32string>{U"MY_CONTROL"}) && rig.start() == "MY_CONTROL");
    // Reopening: on Capture Control Points, the Official tab.
    rig.click(kStaging, "IDC_CANCEL_BUTTON");
    rig.click(kSingle, "IDC_SKIRMISH_GAMES_BUTTON");
    CHECK(rig.fe.skirmish_game_type() == kSkirmishGameControl && rig.control("IDC_GAME_TYPE_LIST")->selected == 2 &&
          items_of(rig.env.gui) == (std::vector<std::u32string>{U"(2) Alpha", U"Twin"}));
}

// t03 / t04 / p4uis: IDC_IMAGE follows the selected row (texture from the host, the start positions as the white numbers 1..N),
// the description box is hidden and empty, and nothing is asked of the host while no row is selected.
void test_skirmish_preview() {
    Rig rig({map_row("_MP_SPACE_KUAT", "TEXT_MAP_NAME_KUAT", 4, true, false), map_row("_MP_SPACE_ABC", "", 2, true, false),
             map_row("_MP_LAND_ALPHA", "TEXT_MAP_NAME_ALPHA", 2, false, false)});
    rig.open_staging();
    const GuiControl* img = rig.control("IDC_IMAGE");
    CHECK(img->image == "tex:_MP_LAND_ALPHA" && img->markers.size() == 3 && img->image_frame);  // the dialog opens on Land
    CHECK(img->markers[0].pos.x == 0.25f && img->markers[0].pos.y == 0.5f && img->markers[1].pos.x == 0.75f);
    // Start i shows the number i + 1 in opaque white, whatever the slot colours are (legacy docs/re/UI.md 9.6.1).
    const Rgba8 white{255, 255, 255, 255};
    CHECK(img->markers[0].label == U"1" && img->markers[1].label == U"2" && img->markers[2].label == U"3");
    CHECK(img->markers[0].color == white && img->markers[1].color == white && img->markers[2].color == white);
    // The description box is switched off and never filled (legacy docs/re/UI.md 9.6.2).
    const GuiControl* desc = rig.control("IDC_SCENARIO_DESCRIPTION_TEXT_BOX");
    CHECK(!desc->visible && desc->text.empty());
    rig.game_type(true);
    CHECK(img->image == "tex:_MP_SPACE_KUAT" && !desc->visible && desc->text.empty());
    rig.select(1);
    CHECK(img->image == "tex:_MP_SPACE_ABC" && !desc->visible && desc->text.empty());
    // A colour change leaves the numbers white.
    rig.colour(0, 4);
    CHECK(img->markers.size() == 3 && img->markers[0].color == white && img->markers[1].color == white);
    // The Land type: its row.
    rig.game_type(false);
    CHECK(img->image == "tex:_MP_LAND_ALPHA" && !desc->visible && desc->text.empty());
    // A tab without rows clears them.
    rig.click(kStaging, "IDC_SELECT_CUSTOM_MAPS");
    CHECK(img->image.empty() && img->markers.empty() && !desc->visible && desc->text.empty());
    // Without a preview provider the image stays empty.
    Rig bare({map_row("_MP_SPACE_KUAT", "", 2, true, false)}, true, false);
    bare.open_staging();
    bare.game_type(true);
    CHECK(bare.control("IDC_IMAGE")->image.empty() && bare.control("IDC_IMAGE")->markers.empty() &&
          !bare.control("IDC_SCENARIO_DESCRIPTION_TEXT_BOX")->visible && bare.control("IDC_SCENARIO_DESCRIPTION_TEXT_BOX")->text.empty());
}

// IDC_PLAYER_COLOR_n of the used slots hold the 9 palette entries as U+25A0 glyphs (drawn as text in
// the entry's colour, no filled box: legacy docs/re/UI.md 3.7.1), the default colour is the slot index, the colour clash rule runs in slot order
// (legacy docs/re/UI.md 9.7), and StartSkirmish carries the chosen indices.
void test_skirmish_colours() {
    Rig rig({map_row("_MP_LAND_X", "", 2, false, false)});
    rig.open_staging();
    for (int32_t slot = 0; slot < 2; ++slot) {
        const GuiControl* c = rig.control(slot == 0 ? "IDC_PLAYER_COLOR_0" : "IDC_PLAYER_COLOR_1");
        CHECK(c->visible && c->items == std::vector<std::u32string>(9, std::u32string(1, 0x25A0)));
        CHECK(c->item_colors == palette9() && c->selected == slot && rig.fe.skirmish_colour(slot) == slot);
    }
    CHECK(!rig.control("IDC_PLAYER_COLOR_2")->visible && rig.fe.skirmish_colour(2) == -1);
    {  // legacy docs/re/UI.md 3.7.1: the selected glyph is drawn as text in its palette colour, with no filled box behind it (no preview
       // here, so no start marker can carry a palette colour)
        Rig flat({map_row("_MP_LAND_X", "", 2, false, false)}, true, false);
        flat.open_staging();
        HudDrawList dl;
        flat.env.gui.build(dl, flat.env.now);
        const Rgba8 c0 = palette9()[0], c1 = palette9()[1];
        bool glyph0 = false, glyph1 = false, box = false;
        for (uint32_t layer = 0; layer < kHudLayers; ++layer) {
            for (const HudQuad& q : dl.items(layer, HudList::Text)) {
                glyph0 = glyph0 || q.color == c0;
                glyph1 = glyph1 || q.color == c1;
            }
            for (const HudQuad& q : dl.items(layer, HudList::Alpha)) box = box || q.color == c0 || q.color == c1;
        }
        CHECK(glyph0 && glyph1 && !box);
    }
    auto colours = [&] {
        rig.acts.clear();
        rig.click(kStaging, "IDC_SKIRMISH_START_GAME_BUTTON");
        return rig.acts.size() == 1 ? rig.acts[0].colors : std::vector<int32_t>{-1};
    };
    // The combos show what the rule leaves, and Start carries it.
    auto shown = [&](int32_t a, int32_t b) {
        return rig.fe.skirmish_colour(0) == a && rig.fe.skirmish_colour(1) == b && rig.control("IDC_PLAYER_COLOR_0")->selected == a &&
               rig.control("IDC_PLAYER_COLOR_1")->selected == b && colours() == (std::vector<int32_t>{a, b});
    };
    CHECK(shown(0, 1));
    rig.colour(1, 7);  // a free colour
    CHECK(shown(0, 7));
    rig.colour(0, 7);  // slot 1's colour: slot 0 wins, slot 1 takes the lowest colour slot 0 does not use
    CHECK(shown(7, 0));
    // Reopening resets to the slot indices.
    rig.click(kStaging, "IDC_CANCEL_BUTTON");
    rig.click(kSingle, "IDC_SKIRMISH_GAMES_BUTTON");
    CHECK(shown(0, 1));
    rig.colour(1, 0);  // (0,1): slot 1 picks slot 0's colour and moves to 1 again
    CHECK(shown(0, 1));
    rig.colour(0, 1);  // (0,1): slot 0 picks 1: slot 1 becomes 0
    CHECK(shown(1, 0));
    rig.click(kStaging, "IDC_CANCEL_BUTTON");
    rig.click(kSingle, "IDC_SKIRMISH_GAMES_BUTTON");
    rig.colour(0, 3);
    CHECK(shown(3, 1));
    rig.colour(0, 1);  // (3,1): slot 0 picks 1: slot 1 becomes 0, not 3
    CHECK(shown(1, 0));
    // Without a palette the combos stay hidden; Start still sends the default indices.
    Rig bare({map_row("_MP_LAND_X", "", 2, false, false)}, false);
    bare.open_staging();
    CHECK(!bare.control("IDC_PLAYER_COLOR_0")->visible && !bare.control("IDC_PLAYER_COLOR_1")->visible && bare.fe.skirmish_colour(0) == -1);
    bare.acts.clear();
    bare.click(kStaging, "IDC_SKIRMISH_START_GAME_BUTTON");
    CHECK(bare.acts.size() == 1 && bare.acts[0].colors == (std::vector<int32_t>{0, 1}));
}

// #435 (docs/re/SKIRMISH_DEFAULT_TEAMS.md [H]): with the team boxes untouched, slot 0 is team 1, the AI slot team 2 and every
// slot opened later team 1 (0xf1230 / 0x2c1f0 / 0xf2690). Start carries those teams.
void test_skirmish_default_teams() {
    Rig rig({map_row("_MP_LAND_EIGHT", "", 8, false, false)});
    rig.env.text.add("TEXT_EASY_AI_PLAYER", u"Easy");
    rig.env.text.add("TEXT_MEDIUM_AI_PLAYER", u"Medium");
    rig.env.text.add("TEXT_HARD_AI_PLAYER", u"Hard");
    rig.env.text.add("TEXT_OPEN_PLAYER", u"Open");
    rig.open_staging();
    rig.select(0);
    std::vector<int32_t> rows;
    for (int32_t p = 0; p < 8; ++p) {
        const std::string id = "IDC_PLAYER_TEAM_" + std::to_string(p);
        const GuiControl* t = rig.control(id.c_str());
        rows.push_back(t && t->visible && t->items.size() == 8 ? t->selected : -9);
    }
    // 0xfe7c0 [H]: an Open slot's faction, colour and team boxes are blank
    CHECK(rows == (std::vector<int32_t>{0, 1, -1, -1, -1, -1, -1, -1}));
    for (int32_t p = 2; p < 8; ++p) {
        const std::string f = "IDC_PLAYER_FACTION_" + std::to_string(p), c = "IDC_PLAYER_COLOR_" + std::to_string(p);
        const GuiControl *fc = rig.control(f.c_str()), *cc = rig.control(c.c_str());
        CHECK((!fc || fc->selected == -1) && (!cc || cc->selected == -1));
    }
    for (int32_t p = 2; p < 8; ++p) {  // open every slot as an Easy AI; the team boxes stay untouched
        const std::string id = "IDC_PLAYER_NAME_" + std::to_string(p);
        rig.env.gui.find(kStaging)->set_selected(id, 1);
        rig.fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kStaging, id, 1)}, InputFrame{}, rig.acts);
    }
    for (int32_t p = 0; p < 8; ++p) {
        const std::string id = "IDC_PLAYER_TEAM_" + std::to_string(p);
        const GuiControl* t = rig.control(id.c_str());
        CHECK(t && t->selected == (p == 1 ? 1 : 0));
    }
    for (int32_t p = 2; p < 8; ++p) {  // an opened slot fills its faction and colour
        const std::string f = "IDC_PLAYER_FACTION_" + std::to_string(p), c = "IDC_PLAYER_COLOR_" + std::to_string(p);
        const GuiControl *fc = rig.control(f.c_str()), *cc = rig.control(c.c_str());
        CHECK((!fc || fc->items.empty() || fc->selected >= 0) && (!cc || cc->items.empty() || cc->selected >= 0));
    }
    CHECK(rig.start() == "_MP_LAND_EIGHT");
    CHECK(rig.acts.size() == 1 && rig.acts[0].teams == (std::vector<int32_t>{1, 2, 1, 1, 1, 1, 1, 1}));
    {  // 0xfa1c0 [H]: the rows read "%ls %d" of TEXT_MP_TEAM_NUMBER
        Rig named({map_row("_MP_LAND_X", "", 2, false, false)});
        named.env.text.add("TEXT_MP_TEAM_NUMBER", u"Team");
        named.open_staging();
        CHECK(named.control("IDC_PLAYER_TEAM_0")->items == (std::vector<std::u32string>{U"Team 1", U"Team 2"}));
    }
    std::printf("skirmish default teams: slots 0..7 open on");
    for (int32_t r : rows) std::printf(" %d", r + 1);
    std::printf("\n");
}

// #2176 (0x103a40, 0x102320 [H]): start i of the map picture shows the preview icon of team i's faction under its number.
void test_skirmish_start_icons() {
    Rig rig({map_row("_MP_LAND_X", "", 3, false, false)}, true, true, [](MenuProviders& p) {
        p.skirmish_factions = {{"Rebel", "", "rebel.tga"}, {"Empire", "", "empire.tga"}};
    });
    rig.open_staging();
    const auto icons = [&] {
        std::vector<std::string> out;
        for (const GuiMarker& m : rig.control("IDC_IMAGE")->markers) out.push_back(m.icon);
        return out;
    };
    const auto pick = [&](const char* id, int32_t row) {
        rig.env.gui.find(kStaging)->set_selected(id, row);
        rig.fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kStaging, id, row)}, InputFrame{}, rig.acts);
    };
    using Icons = std::vector<std::string>;
    CHECK((icons() == Icons{"rebel.tga", "empire.tga", ""}));  // team 3 has no players
    CHECK(rig.control("IDC_IMAGE")->markers[0].label == U"1" && rig.control("IDC_IMAGE")->markers[2].label == U"3");
    pick("IDC_PLAYER_FACTION_0", 1);
    CHECK((icons() == Icons{"empire.tga", "empire.tga", ""}));
    pick("IDC_PLAYER_TEAM_1", 2);  // the start follows the team, not the slot
    CHECK((icons() == Icons{"empire.tga", "", "empire.tga"}));
    pick("IDC_PLAYER_NAME_2", 1);  // slot 2 opens on team 1 as Rebel: two factions on one team
    CHECK((icons() == Icons{"", "", "empire.tga"}));
    pick("IDC_PLAYER_FACTION_2", 1);
    CHECK((icons() == Icons{"empire.tga", "", "empire.tga"}));
    rig.select(0);
    CHECK((icons() == Icons{"empire.tga", "", "empire.tga"}));
}

// modc t47 (SKIRMISH_SETUP §2.8): the staging dialog opens slot 0 on the profile's faction (by name; row 0 when none is
// stored or the list lacks it) and colour; the AI slot takes that row XOR 1 (0 when the list has no such row) and colour 1,
// or 2 when the local colour is 1.
void test_skirmish_slot_defaults() {
    SkirmishProfile prof;
    auto with = [&prof](std::vector<SkirmishFaction> factions) {
        return [&prof, factions](MenuProviders& p) {
            p.skirmish_factions = factions;
            p.skirmish_profile = [&prof] { return prof; };
        };
    };
    const std::vector<SkirmishFaction> three = {{"Rebel", ""}, {"Empire", ""}, {"Underworld", ""}};
    struct Want {
        int32_t f0, f1, c0, c1;
    };
    auto check = [&](const std::vector<SkirmishFaction>& factions, Want w) {
        Rig rig({map_row("_MP_LAND_X", "", 2, false, false)}, true, false, with(factions));
        rig.open_staging();
        const bool ok = rig.control("IDC_PLAYER_FACTION_0")->selected == w.f0 && rig.control("IDC_PLAYER_FACTION_1")->selected == w.f1 &&
                        rig.fe.skirmish_colour(0) == w.c0 && rig.fe.skirmish_colour(1) == w.c1;
        if (!ok)
            std::printf("slot defaults: factions %d / %d, colours %d / %d\n", rig.control("IDC_PLAYER_FACTION_0")->selected,
                        rig.control("IDC_PLAYER_FACTION_1")->selected, rig.fe.skirmish_colour(0), rig.fe.skirmish_colour(1));
        return ok;
    };
    CHECK(check(three, {0, 1, 0, 1}));  // a fresh profile: rows 0 / 1, colours 0 / 1
    prof = {"Empire", 1};
    CHECK(check(three, {1, 0, 1, 2}));  // retail run 2026-11-17: index 1 -> AI row 0; local colour 1 -> AI colour 2
    prof = {"Underworld", 4};
    CHECK(check(three, {2, 0, 4, 1}));  // 2 XOR 1 = 3: no such row -> 0
    prof = {"Chiss", -1};
    CHECK(check(three, {0, 1, 0, 1}));  // a faction the list lacks: row 0; no colour stored: the slot indices
    prof = {"Rebel", 0};
    CHECK(check({{"Rebel", ""}}, {0, 0, 0, 1}));  // one faction: the AI row 0 XOR 1 does not exist -> 0
}

// the staging screen's Select Options opens IDD_INTERNET_STAGING_DIALOG_ADVANCED_SKIRMISH_OPTIONS (retail
// 0xea8d0, not the campaign dialog) with the host's defaults; the win condition rows follow the game type (legacy docs/re/UI.md 9.7: Land
// 0x12..0x14 with 0x13 selected, Space 0x12 / 0x16 with 0x16, Control 0x15 only); HQ forces the pre-built base on and disables
// it, Space unchecks and disables it; Accept stores the values and StartSkirmish carries them; a game type change steps the win
// condition back to the type's default. t06: slot 1 offers TEXT_EASY / MEDIUM / HARD_AI_PLAYER (Medium first), slot 2
// TEXT_OPEN_PLAYER then the three; Start carries each playing slot's difficulty and slot 1's as `difficulty`.
void test_skirmish_options() {
    Rig rig({map_row("_MP_LAND_X", "", 3, false, false), map_row("_MP_SPACE_X", "", 3, true, false)});
    rig.env.text.add("TEXT_WIN_CONDITION_ALL_ENEMY_UNITS_DESTROYED", u"Units");
    rig.env.text.add("TEXT_WIN_CONDITION_ALL_ENEMY_STRUCTURES_DESTROYED", u"Structures");
    rig.env.text.add("TEXT_WIN_CONDITION_ENEMY_COMMAND_HQ_DESTROYED", u"HQ");
    rig.env.text.add("TEXT_WIN_CONDITION_CONTROL_POINT_DOMINATION", u"Control");
    rig.env.text.add("TEXT_WIN_CONDITION_SPACE_ENEMY_STARBASE_DESTROYED", u"Starbase");
    rig.env.text.add("TEXT_EASY_AI_PLAYER", u"Easy");
    rig.env.text.add("TEXT_MEDIUM_AI_PLAYER", u"Medium");
    rig.env.text.add("TEXT_HARD_AI_PLAYER", u"Hard");
    rig.env.text.add("TEXT_OPEN_PLAYER", u"Open");
    rig.open_staging();
    rig.select(0);
    // t06: the AI slot combos
    CHECK(rig.control("IDC_PLAYER_NAME_1")->items == (std::vector<std::u32string>{U"Easy", U"Medium", U"Hard"}) &&
          rig.control("IDC_PLAYER_NAME_1")->selected == 0);
    CHECK(rig.control("IDC_PLAYER_NAME_2")->items == (std::vector<std::u32string>{U"Open", U"Easy", U"Medium", U"Hard"}) &&
          rig.control("IDC_PLAYER_NAME_2")->selected == 0);
    auto opts = [&](const GuiDialog* o, const char* id) { return o ? o->get(id) : nullptr; };
    // #2187: after a skirmish the setup is back in place of the main menu, with the last map.
    rig.fe.show_main_menu();
    rig.fe.show_skirmish_setup();
    CHECK(rig.fe.top() == kStaging && rig.env.gui.open_names().size() == 1 && selected_of(rig.env.gui) == 0);
    // Select Options on Land: the skirmish dialog, the defaults, the Land rows with 0x13 selected.
    rig.click(kStaging, "IDC_SELECT_OPTIONS");
    CHECK(rig.fe.top() == kSkirmishOptions);
    const GuiDialog* o = rig.env.gui.find(kSkirmishOptions);
    CHECK(o != nullptr);
    if (!o) return;
    CHECK(opts(o, "IDC_WIN_CONDITION_COMBO")->items == (std::vector<std::u32string>{U"Units", U"Structures", U"HQ"}) &&
          opts(o, "IDC_WIN_CONDITION_COMBO")->selected == 1);
    CHECK(opts(o, "IDC_ALLOW_HEROES")->checked && opts(o, "IDC_PRE_BUILT_BASE")->checked && opts(o, "IDC_PRE_BUILT_BASE")->enabled);
    // HQ: the pre-built base forced on and disabled.
    rig.env.gui.find(kSkirmishOptions)->set_checked("IDC_PRE_BUILT_BASE", false);
    rig.env.gui.find(kSkirmishOptions)->set_selected("IDC_WIN_CONDITION_COMBO", 2);
    rig.fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kSkirmishOptions, "IDC_WIN_CONDITION_COMBO", 2)}, InputFrame{}, rig.acts);
    CHECK(opts(o, "IDC_PRE_BUILT_BASE")->checked && !opts(o, "IDC_PRE_BUILT_BASE")->enabled);
    rig.env.gui.find(kSkirmishOptions)->set_checked("IDC_ALLOW_HEROES", false);
    rig.env.gui.find(kSkirmishOptions)->set_value("IDC_SKIRMISH_CREDITS_SLIDER", 4);
    rig.click(kSkirmishOptions, "IDC_BUTTON_ACCEPT");
    CHECK(rig.fe.top() == kStaging);
    // t06: slot 1 Hard, slot 2 Easy (playing)
    rig.env.gui.find(kStaging)->set_selected("IDC_PLAYER_NAME_1", 2);
    rig.env.gui.find(kStaging)->set_selected("IDC_PLAYER_NAME_2", 1);
    rig.acts.clear();
    rig.click(kStaging, "IDC_SKIRMISH_START_GAME_BUTTON");
    CHECK(rig.acts.size() == 1);
    if (rig.acts.size() == 1) {
        const MenuAction& a = rig.acts[0];
        std::printf("skirmish options: set %d credits %d win 0x%x heroes %d prebuilt %d; difficulties", a.skirmish_options.set ? 1 : 0,
                    a.skirmish_options.credits, a.skirmish_options.win_condition, a.skirmish_options.heroes ? 1 : 0,
                    a.skirmish_options.prebuilt_base ? 1 : 0);
        for (const int32_t v : a.difficulties) std::printf(" %d", v);
        std::printf(" (slot 1: %d)\n", a.difficulty);
        CHECK(a.skirmish_options.set && a.skirmish_options.credits == 4000 && a.skirmish_options.win_condition == kWinCommandHq &&
              !a.skirmish_options.heroes && a.skirmish_options.prebuilt_base && a.skirmish_options.starting_units);
        CHECK(a.difficulties == (std::vector<int32_t>{1, 2, 0}) && a.difficulty == 2 && a.factions.size() == 3);
    }
    // Space: the win condition steps back to the type's default (0x16) and the pre-built base is off and disabled.
    rig.game_type(true);
    rig.click(kStaging, "IDC_SELECT_OPTIONS");
    o = rig.env.gui.find(kSkirmishOptions);
    CHECK(o && opts(o, "IDC_WIN_CONDITION_COMBO")->items == (std::vector<std::u32string>{U"Units", U"Starbase"}) &&
          opts(o, "IDC_WIN_CONDITION_COMBO")->selected == 1 && !opts(o, "IDC_PRE_BUILT_BASE")->checked && !opts(o, "IDC_PRE_BUILT_BASE")->enabled);
    rig.click(kSkirmishOptions, "IDC_CANCEL_BUTTON");
    // Control points: one row.
    rig.set_type(kSkirmishGameControl);
    rig.click(kStaging, "IDC_SELECT_OPTIONS");
    o = rig.env.gui.find(kSkirmishOptions);
    CHECK(o && opts(o, "IDC_WIN_CONDITION_COMBO")->items == (std::vector<std::u32string>{U"Control"}));
}

// mcx4 t19 (legacy docs/re/MCX5_RE_ANSWERS.md Q3.1 [H], readers 0xed4b0 / 0xed610): the advanced game options' tech sliders
// span the selected campaign's [Min_Custom_Tech_Level - adj, Max_Custom_Tech_Level - adj], adj = the selected faction's
// Displayed_Tech_Level_Adjustment; the campaign ctor's 1 / 5 when the campaign sets neither.
// ledger: verifies Campaign.Min_Custom_Tech_Level
// ledger: verifies Campaign.Max_Custom_Tech_Level
void test_custom_tech_range() {
    // The campaign fields reach the menu choice (ctor defaults when absent).
    data::CampaignDef plain, custom;
    plain.name = "GC_Plain";
    plain.campaign_set = "Set_Plain";
    plain.starting_active_player = "Empire";
    plain.raw.emplace_back("Supports_Custom_Settings", "True");
    custom = plain;
    custom.name = "GC_Custom";
    custom.campaign_set = "Set_Custom";
    custom.starting_active_player = "Rebel";
    custom.raw.emplace_back("Min_Custom_Tech_Level", " 2 ");
    custom.raw.emplace_back("Max_Custom_Tech_Level", "4");
    const data::CampaignDef* defs[] = {&plain, &custom};
    const CampaignMenu built = build_campaign_menu(std::span<const data::CampaignDef* const>(defs));
    CHECK(built.custom.size() == 2u);
    if (built.custom.size() == 2u) {
        const CampaignChoice& a = built.custom[0].factions.at(0);
        const CampaignChoice& b = built.custom[1].factions.at(0);
        CHECK(a.min_custom_tech == 1 && a.max_custom_tech == 5 && b.min_custom_tech == 2 && b.max_custom_tech == 4);
    }
    // The range: shifted by the adjustment, hi never below lo.
    CampaignChoice c{"GC", "Rebel", 1, 5};
    CHECK(tech_slider_range(c, 0) == (TechSliderRange{1, 5, 0}));
    CHECK(tech_slider_range(c, 1) == (TechSliderRange{0, 4, 1}));
    CHECK(tech_slider_range(CampaignChoice{"GC", "Rebel", 4, 2}, 0) == (TechSliderRange{4, 4, 0}));

    // Through the dialogs: custom staging -> Select Options and Play read the current set and faction.
    constexpr const char* kTechRc = R"RC(
IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG DIALOGEX 0, 0, 620, 441
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    PUSHBUTTON      "x",IDC_CANCEL_BUTTON,19,398,190,24
    PUSHBUTTON      "x",IDC_PLAY_BUTTON,405,398,190,24
    PUSHBUTTON      "x",IDC_SELECT_OPTIONS,240,398,150,24
    PUSHBUTTON      "x",IDC_SELECT_OFFICIAL_MAPS,32,10,285,24
    PUSHBUTTON      "x",IDC_SELECT_CUSTOM_MAPS,32,39,285,24
    LISTBOX         IDC_STAGING_MAP_LIST,18,68,380,327,LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    COMBOBOX        IDC_FACTION_COMBO,410,68,150,128,CBS_DROPDOWNLIST | WS_TABSTOP
    CONTROL         "",IDC_RADIO_CUSTOM_HARD,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,410,200,25,25
    CONTROL         "",IDC_RADIO_CUSTOM_EASY,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,410,160,25,25
    CONTROL         "",IDC_RADIO_CUSTOM_MEDIUM,"Button",BS_AUTORADIOBUTTON | BS_PUSHLIKE,410,180,25,25
    LTEXT           "Admiral",IDC_DIFFICULTY3,435,200,115,20
END

IDD_CAMPAIGN_ADVANCED_OPTIONS_DIALOG DIALOGEX 0, 0, 400, 300
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    CONTROL         "",IDC_SKIRMISH_CREDITS_SLIDER,"msctls_trackbar32",TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,10,10,300,14
    LTEXT           "0",IDC_SKIRMISH_CREDITS_VALUE,320,10,60,14
    CONTROL         "",IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER,"msctls_trackbar32",TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,10,40,300,14
    LTEXT           "0",IDC_SKIRMISH_STARTING_TECH_LEVEL_VALUE,320,40,60,14
    CONTROL         "",IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER,"msctls_trackbar32",TBS_BOTH | TBS_NOTICKS | WS_TABSTOP,10,70,300,14
    LTEXT           "0",IDC_SKIRMISH_MAX_TECH_LEVEL_VALUE,320,70,60,14
    COMBOBOX        IDC_ALLOW_AUTORESOLVE_COMBO,10,100,200,95,CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP
    CONTROL         "x",IDC_ALLOW_RANDOM_EVENTS,"Button",BS_AUTOCHECKBOX | WS_TABSTOP,10,130,200,16
    PUSHBUTTON      "x",IDC_BUTTON_ACCEPT,10,260,100,24
    PUSHBUTTON      "x",IDC_CANCEL_BUTTON,120,260,100,24
    PUSHBUTTON      "x",IDC_DEFAULTS_BUTTON,230,260,100,24
END
)RC";
    constexpr const char* kCustom = "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG";
    constexpr const char* kOptions = "IDD_CAMPAIGN_ADVANCED_OPTIONS_DIALOG";
    Env env;
    env.script.merge(kTechRc);
    for (int32_t n = 1; n <= 5; ++n)
        env.text.add("TEXT_TECH_LEVEL_" + std::to_string(n), u"Tech " + std::u16string(1, static_cast<char16_t>(u'0' + n)));
    CampaignMenu menu;
    CampaignSetInfo set;
    set.set = "Set_Custom";
    set.custom = true;
    set.factions = {{"GC_Empire", "Empire", 1, 5}, {"GC_Rebel", "Rebel", 1, 5}};
    menu.custom.push_back(set);
    set.set = "Set_Short";
    set.factions = {{"GC_Short", "Empire", 2, 3}};
    menu.custom.push_back(set);
    set.custom = false;
    set.sort_order = 1;
    set.set = "Loader";
    set.factions = {{"GC_Loader", "Empire"}};
    menu.custom.push_back(set);
    MenuProviders p;
    p.tech_adjustment = [](std::string_view f) { return f == "Rebel" ? 1 : 0; };  // FoC: Rebel +1
    p.skirmish_factions = {{"Empire", ""}, {"Rebel", ""}};
    p.game_option_defaults.start_tech = 1;
    p.game_option_defaults.max_tech = 5;
    FrontEnd fe;
    fe.init(env.gui, menu, p);
    std::vector<MenuAction> acts;
    const auto click = [&](const char* dialog, const char* control) {
        fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Clicked, dialog, control)}, InputFrame{}, acts);
    };
    click(kSingle, "IDC_CUSTOM_CAMPAIGN_BUTTON");
    GuiDialog* staging = env.gui.find(kCustom);
    CHECK(staging != nullptr);
    if (!staging) return;
    // #1032 (retail capture retail-1032-gc-setup-dialog.jpg [M]): Official Maps shows, Custom Maps shows greyed out when
    // there are no custom maps (the port has none).
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_STAGING_MAP_LIST", 0)}, InputFrame{}, acts);
    CHECK(staging->get("IDC_SELECT_OFFICIAL_MAPS")->visible && staging->get("IDC_SELECT_OFFICIAL_MAPS")->enabled);
    CHECK(staging->get("IDC_SELECT_CUSTOM_MAPS")->visible && !staging->get("IDC_SELECT_CUSTOM_MAPS")->enabled);
    const auto slider = [&](const char* id) { return env.gui.find(kOptions) ? env.gui.find(kOptions)->get(id) : nullptr; };
    // Empire (adjustment 0): 1..5, the defaults as they are.
    const auto pick_faction = [&](int32_t row) {
        staging->set_selected("IDC_FACTION_COMBO", row);
        fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_FACTION_COMBO", row)}, InputFrame{}, acts);
    };
    pick_faction(0);
    click(kCustom, "IDC_SELECT_OPTIONS");
    const GuiControl* st = slider("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER");
    const GuiControl* mx = slider("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER");
    CHECK(st && mx && st->range_min == 1 && st->range_max == 5 && st->value == 1 && mx->value == 5);
    click(kOptions, "IDC_CANCEL_BUTTON");
    // Rebel (adjustment +1): 0..4; the default max 5 is clamped to 4; the label shows the displayed level (value + 1).
    pick_faction(1);
    click(kCustom, "IDC_SELECT_OPTIONS");
    st = slider("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER");
    mx = slider("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER");
    CHECK(st && mx && st->range_min == 0 && st->range_max == 4 && st->value == 1 && mx->value == 4);
    const GuiControl* label = slider("IDC_SKIRMISH_MAX_TECH_LEVEL_VALUE");
    CHECK(label && label->text == U"Tech 5");
    env.gui.find(kOptions)->set_value("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER", 0);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::ValueChanged, kOptions, "IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER", 0)},
              InputFrame{}, acts);
    click(kOptions, "IDC_BUTTON_ACCEPT");
    acts.clear();
    click(kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1u && acts[0].campaign == "GC_Rebel" && acts[0].faction == "Rebel" && acts[0].game_options.set &&
          acts[0].game_options.start_tech == 0 && acts[0].game_options.max_tech == 4);

    // mcx8 t10 (legacy docs/re/AI_GALACTIC_TOKENS.md §4 [H]): `set` is retail's flag 0x20 "an option was changed", not "accepted".
    // The start above copied the options and cleared it: a second start in the same run uses the campaign's own values.
    acts.clear();
    click(kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1u && !acts[0].game_options.set && acts[0].game_options.start_tech == 0);
    // Accepting without a change keeps it clear; the dialog shows the values accepted last; random events are cleared
    // and greyed (FoC: flag 0x10 is never set).
    click(kCustom, "IDC_SELECT_OPTIONS");
    st = slider("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER");
    const GuiControl* random = slider("IDC_ALLOW_RANDOM_EVENTS");
    CHECK(st && st->value == 0 && random && !random->checked && !random->enabled);
    click(kOptions, "IDC_BUTTON_ACCEPT");
    acts.clear();
    click(kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1u && !acts[0].game_options.set);
    // A slider event sets it, Defaults clears it again.
    click(kCustom, "IDC_SELECT_OPTIONS");
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::ValueChanged, kOptions, "IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER", 3)},
              InputFrame{}, acts);
    click(kOptions, "IDC_DEFAULTS_BUTTON");
    click(kOptions, "IDC_BUTTON_ACCEPT");
    acts.clear();
    click(kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1u && !acts[0].game_options.set && !acts[0].game_options.random_events);
    // Changed and accepted: set, random events off (Game.InterventionsEnabled 0.0 in the session).
    click(kCustom, "IDC_SELECT_OPTIONS");
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::ValueChanged, kOptions, "IDC_SKIRMISH_CREDITS_SLIDER", 4)}, InputFrame{}, acts);
    click(kOptions, "IDC_BUTTON_ACCEPT");
    acts.clear();
    click(kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1u && acts[0].game_options.set && !acts[0].game_options.random_events);

    staging->set_selected("IDC_STAGING_MAP_LIST", 1);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_STAGING_MAP_LIST", 1)}, InputFrame{}, acts);
    // #2176: the short set has no Rebel campaign, so nothing can be started until Empire is picked.
    CHECK(!staging->get("IDC_PLAY_BUTTON")->enabled && !staging->get("IDC_SELECT_OPTIONS")->enabled &&
          staging->get("IDC_SELECT_OPTIONS")->visible);
    acts.clear();
    click(kCustom, "IDC_PLAY_BUTTON");
    click(kCustom, "IDC_SELECT_OPTIONS");
    CHECK(acts.empty() && !env.gui.find(kOptions));
    pick_faction(0);
    CHECK(staging->get("IDC_PLAY_BUTTON")->enabled && staging->get("IDC_SELECT_OPTIONS")->enabled);
    click(kCustom, "IDC_SELECT_OPTIONS");
    st = slider("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER");
    CHECK(st && st->range_min == 2 && st->range_max == 3);
    click(kOptions, "IDC_CANCEL_BUTTON");
    acts.clear();
    click(kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1u && acts[0].campaign == "GC_Short" && acts[0].faction == "Empire" && !acts[0].game_options.set);

    // A scripted loader supplies its own start-year choice after Play. Previous slider overrides must not leak in.
    click(kCustom, "IDC_SELECT_OPTIONS");
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::ValueChanged, kOptions, "IDC_SKIRMISH_CREDITS_SLIDER", 4)}, InputFrame{}, acts);
    click(kOptions, "IDC_BUTTON_ACCEPT");
    staging->set_selected("IDC_STAGING_MAP_LIST", 2);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_STAGING_MAP_LIST", 2)}, InputFrame{}, acts);
    CHECK(!staging->get("IDC_SELECT_OPTIONS")->visible);
    CHECK(staging->get("IDC_RADIO_CUSTOM_MEDIUM")->checked);
    for (const char* radio : {"IDC_DIFFICULTY3", "IDC_RADIO_CUSTOM_EASY"}) {
        acts.clear();
        fe.update(env.click(kCustom, radio), InputFrame{}, acts);
        click(kCustom, "IDC_PLAY_BUTTON");
        CHECK(acts.size() == 1 && acts.front().campaign == "GC_Loader" && !acts.front().game_options.set &&
              acts.front().difficulty == (std::string_view(radio) == "IDC_DIFFICULTY3" ? 2 : 0));
    }
    staging->set_selected("IDC_STAGING_MAP_LIST", 1);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_STAGING_MAP_LIST", 1)}, InputFrame{}, acts);
    CHECK(staging->get("IDC_SELECT_OPTIONS")->visible);
    pick_faction(-1);
    CHECK(!staging->get("IDC_PLAY_BUTTON")->enabled);
    acts.clear();
    click(kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.empty());
    staging->set_selected("IDC_STAGING_MAP_LIST", -1);
    staging->set_selected("IDC_FACTION_COMBO", 0);
    click(kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.empty());
}

// #2176 (0x943c0, 0x95ca0 [H]): the faction combo lists every playable faction in data order, not the set's own, and opens on
// the last one; the pick stays when another set is selected.
void test_custom_faction_list() {
    constexpr const char* kFactionRc = R"RC(
IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG DIALOGEX 0, 0, 1000, 625
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    PUSHBUTTON      "x",IDC_PLAY_BUTTON,24,571,111,24
    PUSHBUTTON      "x",IDC_SELECT_OPTIONS,24,530,186,24
    LISTBOX         IDC_STAGING_MAP_LIST,25,85,300,440,LBS_SORT | WS_VSCROLL | WS_TABSTOP
    COMBOBOX        IDC_FACTION_COMBO,25,50,196,200,CBS_DROPDOWN | CBS_SORT | WS_VSCROLL | WS_TABSTOP
END
)RC";
    constexpr const char* kCustom = "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG";
    Env env;
    env.script.merge(kFactionRc);
    // #1625: tied FotR sets arrive in file CRC order. Their labels sort differently from their Text_IDs.
    env.text.add("TEXT_CW_SMALL", u"The Clone Wars - Small");
    env.text.add("TEXT_EG_LARGE", u"known Galaxy - Large");
    env.text.add("TEXT_OTHER", u"Another campaign");
    CampaignMenu menu;
    CampaignSetInfo set;
    set.sort_order = 3;
    set.set = "CloneWars_Small";
    set.text_id = "TEXT_CW_SMALL";
    set.factions = {{"O_League", "LEAGUE"}};
    menu.custom.push_back(set);
    set.set = "Known_Galaxy_Large";
    set.text_id = "TEXT_EG_LARGE";
    set.factions = {{"L_Corporate", "Corporate"}, {"L_Empire", "Empire"}};
    menu.custom.push_back(set);
    set.sort_order = 4;
    set.set = "Other";
    set.text_id = "TEXT_OTHER";
    set.factions = {{"Other_Empire", "Empire"}};
    menu.custom.push_back(set);
    MenuProviders p;
    p.skirmish_factions = {{"Rebel", ""}, {"Empire", ""}, {"Corporate", ""}, {"Warlords", ""}, {"League", ""}};
    FrontEnd fe;
    fe.init(env.gui, menu, p);
    std::vector<MenuAction> acts;
    const auto send = [&](GuiEvent::Kind kind, const char* dialog, const char* control, int32_t row = 0) {
        fe.update(std::vector<GuiEvent>{event(kind, dialog, control, row)}, InputFrame{}, acts);
    };
    send(GuiEvent::Kind::Clicked, kSingle, "IDC_CUSTOM_CAMPAIGN_BUTTON");
    GuiDialog* d = env.gui.find(kCustom);
    CHECK(d != nullptr);
    if (!d) return;
    const GuiControl* maps = d->get("IDC_STAGING_MAP_LIST");
    const std::vector<std::u32string> expected{U"known Galaxy - Large", U"The Clone Wars - Small", U"Another campaign"};
    CHECK(maps && maps->items == expected);
    const auto& rows = fe.campaign_menu().custom;
    CHECK(rows.size() == 3 && rows[0].set == "Known_Galaxy_Large" && rows[1].set == "CloneWars_Small");
    const GuiControl* fc = d->get("IDC_FACTION_COMBO");
    const GuiControl* play = d->get("IDC_PLAY_BUTTON");
    const GuiControl* options = d->get("IDC_SELECT_OPTIONS");
    CHECK((fc->items == std::vector<std::u32string>{U"Rebel", U"Empire", U"Corporate", U"Warlords", U"League"}));
    CHECK(fc->selected == 4 && !play->enabled && !options->enabled && options->visible);
    CHECK(fe.staging_faction_row() == 2);
    acts.clear();
    send(GuiEvent::Kind::Clicked, kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.empty());
    // The other set has the selected faction (names compare without case).
    d->set_selected("IDC_STAGING_MAP_LIST", 1);
    send(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_STAGING_MAP_LIST", 1);
    CHECK(fc->items.size() == 5 && fc->selected == 4 && play->enabled && !options->visible);
    send(GuiEvent::Kind::Clicked, kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1 && acts[0].campaign == "O_League");
    // Back on the first set, the campaign follows the faction's name, not its row.
    d->set_selected("IDC_STAGING_MAP_LIST", 0);
    send(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_STAGING_MAP_LIST", 0);
    CHECK(!play->enabled);
    d->set_selected("IDC_FACTION_COMBO", 1);
    send(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_FACTION_COMBO", 1);
    CHECK(play->enabled);
    acts.clear();
    send(GuiEvent::Kind::Clicked, kCustom, "IDC_PLAY_BUTTON");
    CHECK(acts.size() == 1 && acts[0].campaign == "L_Empire" && acts[0].faction == "Empire");
}

// #1032 (the map preview 0xfacb0 and its planet pass 0x102c50 [H]): the GC setup dialog's IDC_IMAGE is Galactic_Back.tga
// for every campaign, with the selected campaign's planets as grey i_radar_galactic_planet.tga dots at one fixed scale
// (x + 220) / 440, (y + 260) / 520 of the 5 %-inset area, y up in the galaxy and down in GuiMarker::pos.
void test_custom_map_picture() {
    const auto near = [](Vec2f a, Vec2f b) { return std::abs(a.x - b.x) < 1e-5f && std::abs(a.y - b.y) < 1e-5f; };
    CHECK(near(galactic_map_dot(0.0f, 0.0f), {0.5f, 0.5f}));
    CHECK(near(galactic_map_dot(-220.0f, -260.0f), {0.0f, 1.0f}) && near(galactic_map_dot(220.0f, 260.0f), {1.0f, 0.0f}));
    CHECK(near(galactic_map_dot(110.0f, -130.0f), {0.75f, 0.75f}));
    CHECK(near(galactic_map_dot(500.0f, -900.0f), {1.0f, 1.0f}));  // clamped to the picture

    constexpr const char* kPictureRc = R"RC(
IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG DIALOGEX 0, 0, 620, 441
STYLE DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP
CAPTION "Dialog"
FONT 8, "Arial", 400, 0, 0x0
BEGIN
    PUSHBUTTON      "x",IDC_CANCEL_BUTTON,19,398,190,24
    LISTBOX         IDC_STAGING_MAP_LIST,18,68,380,327,LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP
    COMBOBOX        IDC_FACTION_COMBO,410,68,150,128,CBS_DROPDOWNLIST | WS_TABSTOP
    CONTROL         "Custom2",IDC_IMAGE,"PETROGLYPH_DIALOG_IMAGE",WS_TABSTOP,410,200,200,150
END
)RC";
    constexpr const char* kCustom = "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG";
    Env env;
    env.script.merge(kPictureRc);
    CampaignMenu menu;
    CampaignSetInfo a, b;
    a.set = "Set_Clusters";
    a.factions = {{"GC_A", "Empire", 1, 5}};
    a.map_dots = {galactic_map_dot(-100.0f, 50.0f), galactic_map_dot(0.0f, 0.0f), galactic_map_dot(150.0f, -200.0f)};
    b.set = "Set_Maw";
    b.factions = {{"GC_B", "Rebel", 1, 5}};
    b.map_dots = {galactic_map_dot(150.0f, -200.0f)};  // the same planet: the same spot on every map
    menu.custom = {a, b};
    FrontEnd fe;
    fe.init(env.gui, menu, MenuProviders{});
    std::vector<MenuAction> acts;
    env.gui.open(kCustom);
    GuiDialog* d = env.gui.find(kCustom);
    CHECK(d != nullptr);
    if (!d) return;
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_STAGING_MAP_LIST", 0)}, InputFrame{}, acts);
    const GuiControl* img = d->get("IDC_IMAGE");
    CHECK(img && img->image == "Galactic_Back.tga" && img->markers.size() == 3u && img->image_frame);
    if (img && img->markers.size() == 3u) {
        for (const GuiMarker& m : img->markers)
            CHECK(m.icon == "i_radar_galactic_planet.tga" && m.label.empty() && m.color == (Rgba8{100, 100, 100, 255}));
        CHECK(near(img->markers[2].pos, galactic_map_dot(150.0f, -200.0f)));
    }
    // Another row: the same picture, that campaign's dots.
    d->set_selected("IDC_STAGING_MAP_LIST", 1);
    fe.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, kCustom, "IDC_STAGING_MAP_LIST", 1)}, InputFrame{}, acts);
    img = d->get("IDC_IMAGE");
    CHECK(img && img->image == "Galactic_Back.tga" && img->markers.size() == 1u &&
          near(img->markers[0].pos, galactic_map_dot(150.0f, -200.0f)));
    // Drawn: the dot art centred on its point at its own pixel size (1024 x 768: one canvas unit a pixel), tinted grey.
    env.atlas.add({"i_radar_galactic_planet.tga", 128, 0, 8, 6, true});
    HudDrawList dl;
    env.gui.build(dl, 0.0);
    size_t dots = 0;
    for (uint32_t layer = 0; layer < kHudLayers; ++layer)
        for (const HudQuad& q : dl.items(layer, HudList::Alpha))
            if (q.color == kGalacticMapDotColor && std::abs((q.max.x - q.min.x) - 8.0f) < 1e-3f && std::abs((q.max.y - q.min.y) - 6.0f) < 1e-3f)
                ++dots;
    CHECK(dots == 1u);
}

}  // namespace test_gui_screens_t
