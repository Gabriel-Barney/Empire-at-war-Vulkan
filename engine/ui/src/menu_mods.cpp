#include "menu_dialogs.hpp"

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"

namespace alamo::ui {
using namespace menu_detail;

// the mod picker. The rows come from the host when the dialog opens; the selection starts on the row selected
// last, else the active row, else row 0 (the base game). Reports arrive through set_mod_report and are kept per row id.
void FrontEnd::Mods::fill_mods(FrontEnd& host, GuiDialog& d) {
    mods_ = host.p_.mods ? host.p_.mods() : std::vector<ModPickerEntry>{};
    d.set_text("IDC_STATIC_MEDIUM", host.gui_->port_text(U"Mods"));
    d.set_text("IDC_PORT_MODS_LIST_TEXT", host.gui_->port_text(U"Installed"));
    d.set_text("IDC_PORT_MODS_REPORT_TEXT", host.gui_->port_text(U"Load report"));
    d.set_text("IDC_PORT_MODS_LAUNCH", host.gui_->port_text(U"Launch"));
    std::vector<std::u32string> rows;
    int32_t sel = -1, active = -1;
    for (size_t i = 0; i < mods_.size(); ++i) {
        rows.push_back(mods_[i].active ? mods_[i].label + host.gui_->port_text(U"  (running)") : mods_[i].label);
        if (sel < 0 && mod_chosen_ && mods_[i].id == mod_selected_) sel = static_cast<int32_t>(i);
        if (active < 0 && mods_[i].active) active = static_cast<int32_t>(i);
    }
    if (sel < 0) sel = active >= 0 ? active : (mods_.empty() ? -1 : 0);
    mod_selected_ = sel >= 0 ? mods_[static_cast<size_t>(sel)].id : std::string();
    mod_chosen_ = sel >= 0;
    d.set_items("IDC_PORT_MODS_LIST", std::move(rows), sel);
    show_mod_report(host, d);
}

void FrontEnd::Mods::show_mod_report(FrontEnd& host, GuiDialog& d) {
    const std::vector<std::u32string>* lines = nullptr;
    for (const auto& r : mod_reports_)
        if (r.first == mod_selected_) lines = &r.second;
    bool listed = false, active = false;
    for (const ModPickerEntry& m : mods_)
        if (m.id == mod_selected_) listed = true, active = m.active;
    std::vector<std::u32string> items = lines ? *lines : std::vector<std::u32string>{host.gui_->port_text(U"Checking...")};
    d.set_items("IDC_PORT_MODS_REPORT", std::move(items), -1);
    d.enable("IDC_PORT_MODS_LAUNCH", lines != nullptr && listed && !active);
}

void FrontEnd::Mods::set_mod_report(FrontEnd& host, std::string_view id, std::vector<std::u32string> lines) {
    bool stored = false;
    for (auto& r : mod_reports_)
        if (r.first == id) {
            r.second = std::move(lines);
            stored = true;
            break;
        }
    if (!stored) mod_reports_.emplace_back(std::string(id), std::move(lines));
    if (host.gui_ && id == mod_selected_)
        if (GuiDialog* d = host.gui_->find(kPortModsDialog)) show_mod_report(host, *d);
}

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
