#include "menu_dialogs.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {
using namespace menu_detail;

namespace {
constexpr const char* kDifficultyKeys[3] = {"TEXT_DIFFICULTY_EASY_NAME", "TEXT_DIFFICULTY_NORMAL_NAME",
                                            "TEXT_DIFFICULTY_HARD_NAME"};
}  // namespace

// #452 (0xe9920 [H]): New Campaign. The first click (the profile's TutorialsPlayed empty) has the host write "-1" and asks
// TEXT_SUGGEST_TUTORIAL; later ones open the dialog.
void FrontEnd::Campaign::new_campaign(FrontEnd& host, std::vector<MenuAction>& out) {
    if (!host.main_campaign()) {
        host.go(kCampaignSelect);
        return;
    }
    if (tutorial_asked_ || !host.p_.tutorials_played || !host.p_.tutorials_played().empty()) {
        host.go(kMainCampaign);
        return;
    }
    tutorial_asked_ = true;  // asked once, also before the host's profile says so
    out.push_back(act(MenuAction::Kind::TutorialSuggested));
    host.question_ = Question::SuggestTutorial;
    host.push(host.gui_->has_dialog(kSuggestBox) ? kSuggestBox : kQuit);
}

void FrontEnd::Campaign::fill_campaign_select(FrontEnd& host, GuiDialog& d) {
    std::vector<std::u32string> items;
    for (const CampaignSetInfo& s : host.menu_.story) items.push_back(host.text(s.text_id.empty() ? s.set : s.text_id));
    const int32_t sel = d.get("IDC_CAMPAIGNS_LIST") ? d.get("IDC_CAMPAIGNS_LIST")->selected : -1;
    d.set_items("IDC_CAMPAIGNS_LIST", std::move(items), sel >= 0 ? sel : (host.menu_.story.empty() ? -1 : 0));
    d.set_range("IDC_CAMPAIGN_DIFFICULTY_SLIDER", 0, 2);
    const int32_t diff = host.difficulty_of(d);
    d.set_text("IDC_STATIC_DIFFICULTY_NAME", host.text(kDifficultyKeys[std::clamp(diff, 0, 2)]));
    const GuiControl* list = d.get("IDC_CAMPAIGNS_LIST");
    const CampaignSetInfo* s = list && list->selected >= 0 && static_cast<size_t>(list->selected) < host.menu_.story.size()
                                   ? &host.menu_.story[static_cast<size_t>(list->selected)]
                                   : nullptr;
    const char* buttons[2] = {"IDC_PLAY_FACTION_A_BUTTON", "IDC_PLAY_FACTION_B_BUTTON"};
    for (size_t b = 0; b < 2; ++b) {
        const bool has = s && b < s->factions.size();
        d.show(buttons[b], has);
        if (has) d.set_text(buttons[b], host.faction_label(s->factions[b].faction));
    }
    // IDC_STATIC_DIFFICULTY_DESCRIPTION (one line, 200 x 16 units) keeps its empty .rc caption: retail's code never
    // names it (nor this dialog), so no campaign description is written into it.
}

void FrontEnd::Campaign::fill_custom_staging(FrontEnd& host, GuiDialog& d) {
    std::vector<std::u32string> items;
    for (const CampaignSetInfo& s : host.menu_.custom) items.push_back(host.text(s.text_id.empty() ? s.set : s.text_id));
    const GuiControl* l0 = d.get("IDC_STAGING_MAP_LIST");
    const int32_t sel = l0 && l0->selected >= 0 ? l0->selected : (host.menu_.custom.empty() ? -1 : 0);
    d.set_items("IDC_STAGING_MAP_LIST", std::move(items), sel);
    const CampaignSetInfo* s = staged_set(host, d);
    // #2176 (the opener 0x943c0 [H]): every Is_Playable faction in data order, whatever set is selected; without a
    // selection the row added last is selected.
    std::vector<std::u32string> factions;
    for (const SkirmishFaction& f : host.p_.skirmish_factions) factions.push_back(host.faction_label(f.name));
    const GuiControl* fc = d.get("IDC_FACTION_COMBO");
    const auto rows = static_cast<int32_t>(factions.size());
    const int32_t fsel = fc && fc->selected >= 0 && fc->selected < rows ? fc->selected : rows - 1;
    d.set_items("IDC_FACTION_COMBO", std::move(factions), fsel);
    update_staging_buttons(host, d);
    d.set_text("IDC_CAMPAIGN_DESCRIPTION", s ? host.text(s->description_text) : std::u32string());
    // #1032 (retail capture retail-1032-gc-setup-dialog.jpg [M]): Custom Maps shows under Official Maps, greyed out when
    // there are no custom maps. [port] The port lists no user-made galactic maps, so it is always greyed out.
    d.show("IDC_SELECT_OFFICIAL_MAPS", true);
    d.show("IDC_SELECT_CUSTOM_MAPS", true);
    d.enable("IDC_SELECT_CUSTOM_MAPS", false);
    // #1032 (0xfacb0 / 0x102c50 [H]): the map picture, the galaxy with the selected campaign's planets as grey dots.
    d.set_image("IDC_IMAGE", std::string(kGalacticMapImage));
    if (GuiControl* img = d.get("IDC_IMAGE")) {
        img->image_frame = true;
        img->markers.clear();
        if (s)
            for (const Vec2f& p : s->map_dots) img->markers.push_back({p, {}, kGalacticMapDotColor, std::string(kGalacticMapDot)});
    }
}

const CampaignSetInfo* FrontEnd::Campaign::staged_set(const FrontEnd& host, const GuiDialog& d) const {
    const GuiControl* list = d.get("IDC_STAGING_MAP_LIST");
    if (!list || list->selected < 0 || static_cast<size_t>(list->selected) >= host.menu_.custom.size()) return nullptr;
    return &host.menu_.custom[static_cast<size_t>(list->selected)];
}

const CampaignChoice* FrontEnd::Campaign::staged_campaign(const FrontEnd& host, const GuiDialog& d) const {
    const CampaignSetInfo* s = staged_set(host, d);
    const GuiControl* fc = d.get("IDC_FACTION_COMBO");
    if (!s || !fc || fc->selected < 0 || static_cast<size_t>(fc->selected) >= host.p_.skirmish_factions.size()) return nullptr;
    const std::string& faction = host.p_.skirmish_factions[static_cast<size_t>(fc->selected)].name;
    const auto it = std::find_if(s->factions.begin(), s->factions.end(),
                                 [&](const CampaignChoice& c) { return ascii_iequals(c.faction, faction); });
    return it != s->factions.end() ? &*it : nullptr;
}

// #2176 (0x95ca0 [H], after every selection): without a campaign for the selected faction Play and Select Options are greyed
// and the options button stays shown or hidden as it was. With one, the options button shows only for a set that supports
// custom settings; scripted loaders supply their own options (for example a year prompt after Start Game).
void FrontEnd::Campaign::update_staging_buttons(const FrontEnd& host, GuiDialog& d) const {
    const CampaignSetInfo* s = staged_set(host, d);
    const bool playable = staged_campaign(host, d) != nullptr;
    d.enable("IDC_PLAY_BUTTON", playable);
    d.enable("IDC_SELECT_OPTIONS", playable && s->custom);
    if (!s || playable) d.show("IDC_SELECT_OPTIONS", s && s->custom);
}

// IDD_SELECT_TUTORIAL_DIALOG (0xe4c70 [H], after the opener fills the list and on every selection): the selected
// campaign's Description_Text in IDC_CAMPAIGN_DESCRIPTION (Thrawn's Revenge: "Click 'Start Game' below ...").
void FrontEnd::Campaign::fill_tutorial_description(FrontEnd& host, GuiDialog& d) {
    const GuiControl* list = d.get("IDC_STAGING_MAP_LIST");
    const CampaignSetInfo* s = list && list->selected >= 0 && static_cast<size_t>(list->selected) < host.menu_.tutorials.size()
                                   ? &host.menu_.tutorials[static_cast<size_t>(list->selected)]
                                   : nullptr;
    d.set_text("IDC_CAMPAIGN_DESCRIPTION", s && !s->description_text.empty() ? host.text(s->description_text) : std::u32string());
}

namespace {
constexpr const char* kAutoKeys[4] = {"TEXT_ALLOW_AUTORESOLVE_ALWAYS", "TEXT_ALLOW_AUTORESOLVE_NEVER", "TEXT_ALLOW_AUTORESOLVE_ASK",
                                      "TEXT_ALLOW_AUTORESOLVE_OVERWHELMING_ODDS"};
}  // namespace

void FrontEnd::Campaign::fill_game_options(FrontEnd& host, GuiDialog& d, const GameOptionsSetup& o) {
    const int32_t lo = std::max(0, o.min_credits / kCreditStep), hi = std::max(lo, o.max_credits / kCreditStep);
    d.set_range("IDC_SKIRMISH_CREDITS_SLIDER", lo, hi);
    d.set_value("IDC_SKIRMISH_CREDITS_SLIDER", std::clamp(o.credits / kCreditStep, lo, hi));
    // the campaign's custom tech bounds shifted by the faction's adjustment (tech_range_).
    const int32_t tlo = tech_range_.lo, thi = tech_range_.hi;
    d.set_range("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER", tlo, thi);
    d.set_value("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER", std::clamp(o.start_tech, tlo, thi));
    d.set_range("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER", tlo, thi);
    d.set_value("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER", std::clamp(o.max_tech, tlo, thi));
    // CBS_SORT is not acted on by the gadget (legacy docs/re/UI.md 3.7.1 [M]): the rows stay in option order 0..3.
    std::vector<std::u32string> rows;
    for (const char* k : kAutoKeys) rows.push_back(host.text(k));
    d.set_items("IDC_ALLOW_AUTORESOLVE_COMBO", std::move(rows), std::clamp(o.auto_resolve, 0, 3));
    // mcx8 t10 (AI_GALACTIC_TOKENS §4 [M]): FoC clears random events (flag 0x10) when the dialog opens and greys the box;
    // no handler sets it.
    (void)o.random_events;
    d.set_checked("IDC_ALLOW_RANDOM_EVENTS", false);
    d.enable("IDC_ALLOW_RANDOM_EVENTS", false);
    show_game_option_values(host, d);
}

GameOptionsSetup FrontEnd::Campaign::read_game_options(FrontEnd& host, const GuiDialog& d) const {
    GameOptionsSetup o = host.p_.game_option_defaults;
    if (const GuiControl* c = d.get("IDC_SKIRMISH_CREDITS_SLIDER")) o.credits = c->value * kCreditStep;
    const int32_t tlo = tech_range_.lo, thi = tech_range_.hi;  // mcx4 t19
    if (const GuiControl* c = d.get("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER")) o.start_tech = std::clamp(c->value, tlo, thi);
    if (const GuiControl* c = d.get("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER")) o.max_tech = std::clamp(c->value, tlo, thi);
    o.max_tech = std::max(o.max_tech, o.start_tech);
    if (const GuiControl* c = d.get("IDC_ALLOW_AUTORESOLVE_COMBO"); c && c->selected >= 0) o.auto_resolve = std::clamp(c->selected, 0, 3);
    o.random_events = false;  // flag 0x10 is never set in FoC
    o.set = options_changed_;  // flag 0x20, not "accepted"
    return o;
}

// The value statics beside the sliders: the credits amount and "Tech n" (TEXT_TECH_LEVEL_n). mcx4 t19 [port]: n = the
// slider value plus the faction's adjustment (the displayed level, so the label runs Min..Max_Custom_Tech_Level); which
// number retail's label shows is not recovered.
void FrontEnd::Campaign::show_game_option_values(FrontEnd& host, GuiDialog& d) const {
    if (const GuiControl* c = d.get("IDC_SKIRMISH_CREDITS_SLIDER")) d.set_text("IDC_SKIRMISH_CREDITS_VALUE", ascii32(std::to_string(c->value * kCreditStep)));
    auto tech = [&](const char* slider, const char* label) {
        if (const GuiControl* c = d.get(slider))
            d.set_text(label, host.text("TEXT_TECH_LEVEL_" + std::to_string(std::clamp(c->value + tech_range_.adjustment, 1, 5))));
    };
    tech("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER", "IDC_SKIRMISH_STARTING_TECH_LEVEL_VALUE");
    tech("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER", "IDC_SKIRMISH_MAX_TECH_LEVEL_VALUE");
}

// UI5 t08 (legacy docs/re/UI.md §4.5 "Hint list"): "Hint_<control id>" from the game text, wrapped into IDC_HINT_LIST's rows (white); a
// control without a hint shows one blank row. The list is shown from the first hover on.
void FrontEnd::Campaign::show_hint(FrontEnd& host, GuiDialog& d, std::string_view control) {
    if (!d.get("IDC_HINT_LIST")) return;
    const std::string key = "Hint_" + std::string(control);
    const TextDatabase* db = host.gui_->text_db();
    std::u32string hint = db && db->find(key) ? host.gui_->caption_text(key) : std::u32string(U" ");
    host.gui_->set_paragraphs(d, "IDC_HINT_LIST", {std::move(hint)}, Rgba8{255, 255, 255, 255});
    d.show("IDC_HINT_LIST", true);
}

bool FrontEnd::Campaign::handles(std::string_view n) const {
    return ascii_iequals(n, kSingle) || ascii_iequals(n, kTutorial) || ascii_iequals(n, kCampaignSelect) ||
           ascii_iequals(n, kMainCampaign) || ascii_iequals(n, kCustomStaging) || ascii_iequals(n, kAdvanced);
}

void FrontEnd::Campaign::setup(FrontEnd& host, GuiDialog& d) {
    const std::string_view n = d.name();
    if (ascii_iequals(n, kSingle)) {
        d.set_items("IDC_HINT_LIST", {});  // hidden until a button is hovered (legacy docs/re/UI.md §4.5 "Hint list")
        d.show("IDC_HINT_LIST", false);
        d.show("IDC_DEBUG_LOAD_SKIRMISH_MAP_BUTTON", false);
        d.enable("IDC_NEW_CAMPAIGN_BUTTON", !host.menu_.story.empty());
        d.enable("IDC_CUSTOM_CAMPAIGN_BUTTON", !host.menu_.custom.empty());
    } else if (ascii_iequals(n, kCampaignSelect)) {
        d.set_value("IDC_CAMPAIGN_DIFFICULTY_SLIDER", 1);
        fill_campaign_select(host, d);
    } else if (ascii_iequals(n, kMainCampaign)) {  // #452: the opener 0xc4d90 [H]
        d.show("IDC_DIALOG_CLOSE_BUTTON", false);
        d.show("IDC_LOAD_FACTION_A_PROGRESS", false);
        d.set_checked("IDC_RADIO_MEDIUM", true);  // difficulty 1
        main_campaign_started_ = false;
    } else if (ascii_iequals(n, kCustomStaging)) {
        d.set_checked(kCustomDifficulty[1], true);
        constexpr const char* labels[] = {"IDC_DIFFICULTY1", "IDC_DIFFICULTY2", "IDC_DIFFICULTY3"};
        for (int32_t i = 0; i < 3; ++i) {
            if (GuiControl* label = d.get(labels[i])) {
                label->text = host.text(kDifficultyKeys[i]);
                label->label_for = d.find(kCustomDifficulty[i]);
            }
        }
        fill_custom_staging(host, d);
    } else if (ascii_iequals(n, kAdvanced)) {  // the accepted values, else the defaults
        fill_game_options(host, d, game_options_stored_ ? game_options_ : host.p_.game_option_defaults);
        options_changed_ = game_options_.set;  // flag 0x20 stays set until Defaults or a campaign start
    } else if (ascii_iequals(n, kTutorial)) {
        std::vector<std::u32string> items;
        for (const CampaignSetInfo& s : host.menu_.tutorials) items.push_back(host.text(s.text_id.empty() ? s.set : s.text_id));
        d.set_items("IDC_STAGING_MAP_LIST", std::move(items), host.menu_.tutorials.empty() ? -1 : 0);
        fill_tutorial_description(host, d);
    }
}

void FrontEnd::Campaign::event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog;
    if (e.kind == GuiEvent::Kind::Cancel) {
        if (ascii_iequals(n, kSingle) || ascii_iequals(n, kTutorial)) host.go(kMain);
        else if (ascii_iequals(n, kAdvanced)) host.pop();
        else host.go(kSingle);
        return;
    }
    GuiDialog* d = host.gui_->find(n);
    if (e.kind == GuiEvent::Kind::Clicked) {
        const std::string_view c = e.control;
        auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
        if (ascii_iequals(n, kSingle)) {
            if (is("IDC_NEW_CAMPAIGN_BUTTON")) new_campaign(host, out);
            else if (is("IDC_CUSTOM_CAMPAIGN_BUTTON")) host.go(kCustomStaging);
            else if (is("IDC_SKIRMISH_GAMES_BUTTON")) host.go(kSkirmish);
            else if (is("IDC_BACK_BUTTON_MAIN")) host.go(kMain);
            else if (is("IDC_MENU_CREDITS")) out.push_back(act(MenuAction::Kind::ShowCredits));
        } else if (ascii_iequals(n, kCampaignSelect) && d) {
            if (is("IDC_CANCEL_BUTTON")) host.go(kSingle);
            else if (is("IDC_PLAY_FACTION_A_BUTTON") || is("IDC_PLAY_FACTION_B_BUTTON")) {
                const GuiControl* list = d->get("IDC_CAMPAIGNS_LIST");
                const size_t fi = is("IDC_PLAY_FACTION_A_BUTTON") ? 0 : 1;
                if (list && list->selected >= 0 && static_cast<size_t>(list->selected) < host.menu_.story.size()) {
                    const CampaignSetInfo& s = host.menu_.story[static_cast<size_t>(list->selected)];
                    if (fi < s.factions.size()) {
                        MenuAction a = act(MenuAction::Kind::StartCampaign);
                        a.campaign = s.factions[fi].campaign;
                        a.faction = s.factions[fi].faction;
                        a.difficulty = host.difficulty_of(*d);
                        out.push_back(std::move(a));
                    }
                }
            }
        } else if (ascii_iequals(n, kMainCampaign) && d) {  // #452: the handler 0xc5250 [H]
            // EASY / MEDIUM / HARD are one radio group: the checked one is the difficulty (difficulty_of).
            if (is("IDC_CANCEL_BUTTON")) host.go(kSingle);
            else if (is("IDC_MAIN_CAMPAIGN_START") || is("IDC_PLAY_FACTION_A_BUTTON_BIG")) {
                const CampaignChoice* choice = host.main_campaign();
                if (choice && !main_campaign_started_) {  // one start: IDC_PLAY_FACTION_A_BUTTON_BIG stays shown
                    main_campaign_started_ = true;
                    d->show("IDC_CANCEL_BUTTON", false);  // while it loads: Back and Start hidden, the progress bar shown
                    d->show("IDC_MAIN_CAMPAIGN_START", false);
                    d->show("IDC_LOAD_FACTION_A_PROGRESS", true);
                    MenuAction a = act(MenuAction::Kind::StartCampaign);
                    a.campaign = choice->campaign;
                    a.faction = choice->faction;
                    a.difficulty = host.difficulty_of(*d);
                    out.push_back(std::move(a));
                }
            }
        } else if (ascii_iequals(n, kCustomStaging) && d) {
            const CampaignChoice* choice = staged_campaign(host, *d);
            const auto* options = d->get("IDC_SELECT_OPTIONS");
            if (is("IDC_CANCEL_BUTTON")) host.go(kSingle);
            else if (is("IDC_SELECT_OPTIONS") && choice && options && options->visible) {
                // the tech slider range of the selected campaign and faction (MCX5_RE_ANSWERS Q3.1).
                tech_range_ = tech_slider_range(*choice, host.p_.tech_adjustment ? host.p_.tech_adjustment(choice->faction) : 0);
                host.push(kAdvanced);
            } else if (is("IDC_PLAY_BUTTON") && choice) {
                MenuAction a = act(MenuAction::Kind::StartCampaign);
                a.campaign = choice->campaign;
                a.faction = choice->faction;
                a.difficulty = host.difficulty_of(*d);
                if (options && options->visible) a.game_options = game_options_;
                game_options_.set = false;       // retail clears flag 0x20 after the campaign start's copy
                out.push_back(std::move(a));
            }
        } else if (ascii_iequals(n, kAdvanced) && d) {  // ui1 t06
            if (is("IDC_BUTTON_ACCEPT")) {
                game_options_ = read_game_options(host, *d);
                game_options_stored_ = true;
                host.pop();
            } else if (is("IDC_CANCEL_BUTTON")) {
                host.pop();
            } else if (is("IDC_DEFAULTS_BUTTON")) {
                fill_game_options(host, *d, host.p_.game_option_defaults);
                options_changed_ = false;  // Defaults clears flag 0x20
            } else if (is("IDC_ALLOW_RANDOM_EVENTS")) {
                options_changed_ = true;  // a checkbox event sets flag 0x20 (the box is greyed in FoC)
            }
        } else if (ascii_iequals(n, kTutorial) && d) {
            if (is("IDC_CANCEL_BUTTON")) host.go(kMain);
            else if (is("IDC_PLAY_BUTTON")) {
                const GuiControl* list = d->get("IDC_STAGING_MAP_LIST");
                if (list && list->selected >= 0 && static_cast<size_t>(list->selected) < host.menu_.tutorials.size() &&
                    !host.menu_.tutorials[static_cast<size_t>(list->selected)].factions.empty()) {
                    const CampaignSetInfo& s = host.menu_.tutorials[static_cast<size_t>(list->selected)];
                    MenuAction a = act(MenuAction::Kind::StartTutorial);
                    a.campaign = s.factions.front().campaign;
                    a.faction = s.factions.front().faction;
                    out.push_back(std::move(a));
                }
            }
        }
        return;
    }
    if (!d) return;
    if (e.kind == GuiEvent::Kind::Hovered && ascii_iequals(n, kSingle)) show_hint(host, *d, e.control);
    if (e.kind != GuiEvent::Kind::Checked && e.kind != GuiEvent::Kind::SelectionChanged &&
        e.kind != GuiEvent::Kind::DoubleClicked && e.kind != GuiEvent::Kind::ValueChanged) return;
    if (ascii_iequals(n, kCampaignSelect)) fill_campaign_select(host, *d);
    else if (ascii_iequals(n, kCustomStaging) && e.control == "IDC_STAGING_MAP_LIST") fill_custom_staging(host, *d);
    else if (ascii_iequals(n, kCustomStaging) && e.control == "IDC_FACTION_COMBO") update_staging_buttons(host, *d);
    else if (ascii_iequals(n, kTutorial) && e.control == "IDC_STAGING_MAP_LIST") fill_tutorial_description(host, *d);
    else if (ascii_iequals(n, kAdvanced) && e.kind == GuiEvent::Kind::ValueChanged) {  // ui1 t06
        options_changed_ = true;  // every slider event sets flag 0x20
        show_game_option_values(host, *d);
    }
}

}  // namespace alamo::ui
