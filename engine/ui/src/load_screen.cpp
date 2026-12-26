#include "alamo/ui/load_screen.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/gui_screens.hpp"

namespace alamo::ui {

const char* load_screen_dialog(LoadScreenKind k) {
    switch (k) {
        case LoadScreenKind::LandBattle: return "IDD_LAND_BATTLE_LOAD_DIALOG";
        case LoadScreenKind::SpaceBattle: return "IDD_SPACE_BATTLE_LOAD_DIALOG";
        case LoadScreenKind::Skirmish: return "IDD_SKIRMISH_BATTLE_LOAD_DIALOG";
        case LoadScreenKind::LandMission: return "IDD_LAND_MISSION_LOAD_DIALOG";
        case LoadScreenKind::SpaceMission: return "IDD_SPACE_MISSION_LOAD_DIALOG";
    }
    return "";
}

bool is_load_screen_dialog(std::string_view dialog) {
    for (LoadScreenKind k : {LoadScreenKind::LandBattle, LoadScreenKind::SpaceBattle, LoadScreenKind::Skirmish,
                             LoadScreenKind::LandMission, LoadScreenKind::SpaceMission})
        if (ascii_iequals(dialog, load_screen_dialog(k))) return true;
    return false;
}

bool mission_load_screen(bool story_map, bool linked, bool from_save, std::string_view map) {
    return (story_map || linked || from_save) && !map.empty();
}

std::string mission_text_id(std::string_view prefix, std::string_view map) {
    map.remove_prefix(map.find_last_of("/\\") + 1);  // npos + 1 = 0
    if (ascii_iends_with(map, ".ted")) map.remove_suffix(4);
    return std::string(prefix) + ascii_upper(map);
}

LoadScreenKind battle_load_screen(bool mission, bool skirmish, bool space) {
    if (mission) return space ? LoadScreenKind::SpaceMission : LoadScreenKind::LandMission;
    if (skirmish) return LoadScreenKind::Skirmish;
    return space ? LoadScreenKind::SpaceBattle : LoadScreenKind::LandBattle;
}

namespace {
int32_t pct(float f) { return static_cast<int32_t>(std::lround(std::clamp(f, 0.0f, 1.0f) * 100.0f)); }
}  // namespace

std::string load_screen_weather_icon(std::string_view icon) {
    return icon.find("i_pa") == std::string_view::npos ? std::string(icon) : planet_info_weather_icon(icon);
}

bool LoadScreen::open(GuiManager& gui, LoadScreenKind kind, const LoadScreenInfo& info) {
    close();
    GuiDialog* d = open_dialog(gui, load_screen_dialog(kind));
    if (!d) return false;
    gui_ = &gui;
    dialog_ = std::string(d->name());
    info_ = info;
    local_ = 0.0f;
    ready_ = false;
    fill(*d);
    return true;
}

GuiDialog* LoadScreen::open_dialog(GuiManager& gui, std::string_view name) {
    GuiOpenOptions opt;
    opt.opaque_backdrop = true;
    GuiDialog* d = gui.open(name, opt);
    if (d) gui.set_backdrop({});  // the load dialog covers the screen; no front-end backdrop under it [port]
    return d;
}

void LoadScreen::fill(GuiDialog& dlg) {
    GuiDialog* d = &dlg;
    const LoadScreenInfo& info = info_;
    GuiManager& gui = *gui_;
    d->show("IDC_BEGIN_BUTTON", ready_);  // hidden while loading (§5.1 step 1)
    // The fill 0x8f6c0 returns at once without a battle planet: the rc's own text and images stay.
    if (info.place) {
        const std::u32string name = gui_no_asset_name(info.planet_name);
        d->set_text("IDC_STATIC_PLANET_NAME", name.empty() || info.title_prefix.empty() ? name : info.title_prefix + U" " + name);
        if (GuiControl* c = d->get("IDC_STATIC_PLANET_NAME")) c->tint = info.title_color;  // #1149: the owner's colour (0x8f6c0)
        // Caption + its label (IDC_STATIC_MED*, GUIDialogs.rc): an empty text hides both.
        const std::pair<const char*, const char*> captions[] = {{"IDC_STATIC_TERRAIN", "IDC_STATIC_MED3"},
                                                                {"IDC_STATIC_WEATHER", "IDC_STATIC_MED2"},
                                                                {"IDC_STATIC_NATIVE", "IDC_STATIC_MED1"}};
        const std::u32string* caption_text[] = {&info.terrain, &info.weather, &info.natives};
        d->set_text("IDC_STATIC_WILDLIFE", info.wildlife);  // #726 (0x8f6c0): no-op without the control (shipped dialogs)
        for (size_t k = 0; k < 3; ++k) {
            d->set_text(captions[k].first, *caption_text[k]);
            d->show(captions[k].first, !caption_text[k]->empty());
            d->show(captions[k].second, !caption_text[k]->empty());
    }
    const std::string overlay = info.planet_overlay.empty() ? std::string("load_overlay.tga") : info.planet_overlay;
    const std::pair<const char*, const std::string*> images[] = {{"IDC_PLANET_ICON", &info.planet_icon},
                                                                 {"IDC_PLANET_OVERLAY", &overlay},
                                                                 {"IDC_WEATHER_ICON", &info.weather_icon},
                                                                 {"IDC_MAP_ICON", &info.map_icon},
                                                                 {"IDC_NATIVE_ICON", &info.native_icon}};
    for (const auto& [id, tex] : images) {
        d->set_image(id, *tex);
        d->show(id, !tex->empty());
    }
    // #1489 (0x8f6c0 [H]): the map preview keeps its custom-image border (0x1c3930); the other images hide theirs.
    if (GuiControl* m = d->get("IDC_MAP_ICON")) m->image_frame = !info.map_icon.empty();
    constexpr Rgba8 kSkinColor{0, 0, 0, 0};
    gui.set_paragraphs(*d, "IDC_LIST_TACTICAL", info.tactical, Rgba8{50, 200, 255, 255}, kPlanetListWidth);  // as IDD_PLANET_INFO
    gui.set_paragraphs(*d, "IDC_LIST_ADVANTAGE", info.advantages, kSkinColor, kPlanetListWidth);
    gui.set_paragraphs(*d, "IDC_LIST_REFERENCE", info.history, kSkinColor, kPlanetListWidth);
    constexpr Rgba8 kWhite{255, 255, 255, 255};  // 0x8f6c0 [H]: colour table row 1 for both
    d->set_text("IDC_MISSION_STATIC", info.mission_title);
    if (GuiControl* c = d->get("IDC_MISSION_STATIC")) c->tint = kWhite, c->tint_text = true;
    gui.set_paragraphs(*d, "IDC_MISSION_LIST", info.mission_brief, kWhite);
    }
    d->set_value("IDC_PROGRESS_SOLO", 0);
    d->show("IDC_PROGRESS_SOLO", true);
    char id[32];
    for (size_t p = 0; p < 9; ++p) {  // the multiplayer rows [port]
        std::snprintf(id, sizeof id, "IDC_PROGRESS%zu", p);
        d->show(id, false);
        std::snprintf(id, sizeof id, "IDC_PLAYER_NAME_%zu", p);
        d->show(id, false);
    }
    if (ready_) {
        d->set_value("IDC_PROGRESS_SOLO", 100);
        d->focus("IDC_BEGIN_BUTTON");
    }
}

void LoadScreen::close() {
    if (gui_ && !dialog_.empty()) gui_->close(dialog_);
    gui_ = nullptr;
}

void LoadScreen::update(std::span<const GuiEvent> events, std::vector<LoadScreenEvent>& out) {
    if (!gui_) return;
    GuiDialog* d = gui_->find(dialog_);
    if (!d) {
        // #1104: something else closed the dialog before Begin (an Esc the front end took as Back). The load still owns
        // the screen until Begin, so the dialog comes back as it was; without it nothing would ever post Begin.
        d = open_dialog(*gui_, dialog_);
        if (!d) {
            gui_ = nullptr;
            return;
        }
        fill(*d);
    }
    if (progress_) local_ = std::clamp(progress_(), 0.0f, 1.0f);
    d->set_value("IDC_PROGRESS_SOLO", pct(local_));
    if (local_ >= 1.0f && !ready_) {
        ready_ = true;
        d->set_value("IDC_PROGRESS_SOLO", 100);
        out.push_back({LoadScreenEvent::Kind::Ready});
        if (!info_.begin_button) {
            out.push_back({LoadScreenEvent::Kind::Begin});
            close();
            return;
        }
        d->show("IDC_BEGIN_BUTTON", true);
        d->focus("IDC_BEGIN_BUTTON");
        gui_->play_sfx(kLoadScreenReadySfx);  // through the GUI's SFX hook (§5.1 step 4)
    }
    for (const GuiEvent& e : events) {
        if (e.kind == GuiEvent::Kind::Clicked && e.dialog == dialog_ && e.control == "IDC_BEGIN_BUTTON" && ready_) {
            out.push_back({LoadScreenEvent::Kind::Begin});
            close();
            return;
        }
    }
}

}  // namespace alamo::ui
