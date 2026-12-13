#include "menu_dialogs.hpp"

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"

namespace alamo::ui {
using namespace menu_detail;

bool FrontEnd::Mods::handles(std::string_view n) const {
    return ascii_iequals(n, kPortModsDialog);
}

void FrontEnd::Mods::setup(FrontEnd& host, GuiDialog& d) {
    fill_mods(host, d);
}

void FrontEnd::Mods::event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) {
    if (e.kind == GuiEvent::Kind::Cancel) {
        host.go(kMain);
        return;
    }
    GuiDialog* d = host.gui_->find(e.dialog);
    if (!d) return;
    if (e.kind == GuiEvent::Kind::Clicked) {
        const std::string_view c = e.control;
        auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
        const GuiControl* launch = d->get("IDC_PORT_MODS_LAUNCH");
        if (is("IDC_CANCEL_BUTTON")) {
            host.go(kMain);
        } else if (is("IDC_PORT_MODS_LAUNCH") && launch && launch->enabled) {
            MenuAction a = act(MenuAction::Kind::LaunchMod);
            a.mod = mod_selected_;
            out.push_back(std::move(a));
        }
        return;
    }
    if (e.control == "IDC_PORT_MODS_LIST" && e.kind == GuiEvent::Kind::SelectionChanged && e.value >= 0 &&
        static_cast<size_t>(e.value) < mods_.size() && mods_[static_cast<size_t>(e.value)].id != mod_selected_) {
        mod_selected_ = mods_[static_cast<size_t>(e.value)].id;
        show_mod_report(host, *d);
        MenuAction a = act(MenuAction::Kind::CheckMod);
        a.mod = mod_selected_;
        out.push_back(std::move(a));
    }
}

}  // namespace alamo::ui
