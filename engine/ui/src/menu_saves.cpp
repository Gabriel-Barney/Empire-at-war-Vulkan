#include "menu_dialogs.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {
using namespace menu_detail;

bool FrontEnd::Saves::handles(std::string_view n) const {
    return ascii_iequals(n, kSave) || ascii_iequals(n, kLoad);
}

void FrontEnd::Saves::setup(FrontEnd& host, GuiDialog& d) {
    const std::string_view n = d.name();
    fill_saves(host, d);
    if (ascii_iequals(n, kSave)) {  // N1 / t09: a game that cannot be saved now shows why instead of a name
        const std::u32string why = host.p_.save_blocker ? host.p_.save_blocker() : std::u32string();
        save_blocked_ = !why.empty();
        d.enable("IDC_SAVE_GAME_BUTTON", !save_blocked_);
        d.enable("IDC_SAVE_GAME_NAME_EDIT", !save_blocked_);
        d.set_text("IDC_SAVE_GAME_NAME_EDIT", why);
    }
}

void FrontEnd::Saves::event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog;
    if (e.kind == GuiEvent::Kind::Cancel) {
        host.pop();
        return;
    }
    GuiDialog* d = host.gui_->find(n);
    const bool submit = e.kind == GuiEvent::Kind::Submitted && ascii_iequals(n, kSave);
    if (submit || e.kind == GuiEvent::Kind::Clicked) {
        const std::string_view c = submit ? "IDC_SAVE_GAME_BUTTON" : std::string_view(e.control);
        auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
        if (ascii_iequals(n, kSave) && d) {
            if (is("IDC_SAVE_CANCEL_BUTTON")) host.pop();
            else if (is("IDC_SAVE_GAME_BUTTON") && !save_blocked_) {
                const GuiControl* ed = d->get("IDC_SAVE_GAME_NAME_EDIT");
                // t13: the typed name goes out as UTF-8 (sanitize_save_name keeps valid UTF-8), so a selected non-ASCII
                // save is overwritten, not copied under an underscored name.
                const std::string name = ed ? utf32_to_utf8(ed->text) : std::string{};
                if (!name.empty() && host.p_.save_exists && host.p_.save_exists(name)) {  // N1 / t09: overwrite? (Yes = SaveGame)
                    confirm_save_ = name;
                    host.question_ = Question::Overwrite;
                    host.push(kQuit);
                } else if (!name.empty()) {
                    MenuAction a = act(MenuAction::Kind::SaveGame);
                    a.save = name;
                    out.push_back(std::move(a));
                    host.pop();
                }
            } else if (is("IDC_DELETE_GAME_BUTTON")) {
                if (const int32_t si = selected_save(*d); si >= 0) {  // N1 / t09: confirm first
                    confirm_save_ = saves_[static_cast<size_t>(si)].name;
                    host.question_ = Question::Delete;
                    host.push(kQuit);
                }
            }
        } else if (ascii_iequals(n, kLoad) && d) {
            if (is("IDC_LOAD_CANCEL_BUTTON")) host.pop();
            else if (is("IDC_LOAD_GAME_BUTTON") || is("IDC_DELETE_GAME_BUTTON")) {
                const GuiControl* l = d->get("IDC_SAVE_GAME_LIST");
                if (l && is("IDC_LOAD_GAME_BUTTON") && toggle_save_group(host, *d, l->selected)) {
                    // [port: Gabriel] Load on a group row opens / closes it
                } else if (const int32_t si = selected_save(*d); si >= 0) {
                    const std::string& name = saves_[static_cast<size_t>(si)].name;
                    if (is("IDC_DELETE_GAME_BUTTON")) {  // N1 / t09: confirm first
                        confirm_save_ = name;
                        host.question_ = Question::Delete;
                        host.push(kQuit);
                    } else {
                        MenuAction a = act(MenuAction::Kind::LoadGame);
                        a.save = name;
                        out.push_back(std::move(a));
                    }
                }
            }
        }
        return;
    }
    if (!d) return;
    if ((ascii_iequals(n, kSave) || ascii_iequals(n, kLoad)) && e.control == "IDC_SAVE_GAME_LIST" &&
               e.kind == GuiEvent::Kind::RowClicked) {
        toggle_save_group(host, *d, e.value);  // [port: Gabriel] a group row opens / closes
    } else if (ascii_iequals(n, kSave) && e.control == "IDC_SAVE_GAME_LIST" && e.kind == GuiEvent::Kind::SelectionChanged) {
        // N1 / t09: the save's name (the file), not its label.
        if (const int32_t si = row_save(e.value); si >= 0 && !save_blocked_)
            d->set_text("IDC_SAVE_GAME_NAME_EDIT", utf8_to_utf32(saves_[static_cast<size_t>(si)].name));
    } else if (ascii_iequals(n, kLoad) && e.kind == GuiEvent::Kind::DoubleClicked && e.control == "IDC_SAVE_GAME_LIST") {
        if (const int32_t si = row_save(e.value); si >= 0) {
            MenuAction a = act(MenuAction::Kind::LoadGame);
            a.save = saves_[static_cast<size_t>(si)].name;
            out.push_back(std::move(a));
        }
    }
}

}  // namespace alamo::ui
