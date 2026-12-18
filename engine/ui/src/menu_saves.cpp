#include "menu_dialogs.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {
using namespace menu_detail;

namespace {
constexpr char kSaveKeySep = '\x1f';  // before each level of a group key path
}  // namespace

void FrontEnd::Saves::fill_saves(FrontEnd& host, GuiDialog& d) {
    saves_ = host.p_.saves ? host.p_.saves() : std::vector<SaveGameInfo>{};
    if (!saves_.empty()) {  // [port: Gabriel] the newest save's groups open
        std::string path;
        for (const SaveGroupLevel& g : saves_.front().groups) {
            path += kSaveKeySep;
            path += g.key;
            if (std::find(saves_open_.begin(), saves_open_.end(), path) == saves_open_.end()) saves_open_.push_back(path);
        }
    }
    build_save_rows(host, d, -1, 0);
    d.show("IDC_CHECK_RECORDINGS", false);  // replays are not saved games [port]
}

void FrontEnd::Saves::build_save_rows(FrontEnd& host, GuiDialog& d, int32_t selected, int32_t top) {
    // The tree in provider order (newest first): a group sits where its first save is.
    struct Node {
        std::string path;
        const SaveGroupLevel* level = nullptr;
        uint32_t count = 0;
        std::vector<std::pair<int32_t, int32_t>> kids;  // {node, -1} or {-1, save}
    };
    std::vector<Node> nodes(1);
    for (size_t si = 0; si < saves_.size(); ++si) {
        size_t cur = 0;
        ++nodes[0].count;
        for (const SaveGroupLevel& g : saves_[si].groups) {
            const std::string path = nodes[cur].path + kSaveKeySep + g.key;
            size_t next = 0;
            for (const auto& k : nodes[cur].kids)
                if (k.first >= 0 && nodes[static_cast<size_t>(k.first)].path == path) next = static_cast<size_t>(k.first);
            if (next == 0) {
                next = nodes.size();
                nodes[cur].kids.emplace_back(static_cast<int32_t>(next), -1);
                Node n;
                n.path = path;
                n.level = &g;
                nodes.push_back(std::move(n));
            }
            cur = next;
            ++nodes[cur].count;
        }
        nodes[cur].kids.emplace_back(-1, static_cast<int32_t>(si));
    }
    save_rows_.clear();
    std::vector<std::u32string> items;
    std::vector<std::string> icons;
    std::vector<uint8_t> indent;
    auto emit = [&](auto& self, size_t n, uint8_t depth) -> void {
        for (const auto& k : nodes[n].kids) {
            if (k.second >= 0) {
                const SaveGameInfo& s = saves_[static_cast<size_t>(k.second)];
                save_rows_.push_back({k.second, {}});
                items.push_back(s.label.empty() ? utf8_to_utf32(s.name) : s.label);  // t13: names are UTF-8
                icons.push_back(s.icon);
                indent.push_back(depth);
                continue;
            }
            const Node& g = nodes[static_cast<size_t>(k.first)];
            const bool open = std::find(saves_open_.begin(), saves_open_.end(), g.path) != saves_open_.end();
            save_rows_.push_back({-1, g.path});
            items.push_back((open ? std::u32string(U"[-] ") : std::u32string(U"[+] ")) + g.level->label + U"  (" +
                            ascii32(std::to_string(g.count)) + U")");
            icons.push_back(g.level->icon);
            indent.push_back(depth);
            if (open) self(self, static_cast<size_t>(k.first), static_cast<uint8_t>(std::min(depth + 1, 255)));
        }
    };
    emit(emit, 0, 0);
    d.set_items("IDC_SAVE_GAME_LIST", std::move(items), selected);
    if (GuiControl* c = d.get("IDC_SAVE_GAME_LIST")) {
        c->item_icons = std::move(icons);
        c->item_indent = std::move(indent);
    }
    if (top > 0 && host.gui_) host.gui_->scroll_list_to(d, "IDC_SAVE_GAME_LIST", top);
}

int32_t FrontEnd::Saves::row_save(int32_t row) const {
    if (row < 0 || static_cast<size_t>(row) >= save_rows_.size()) return -1;
    const int32_t s = save_rows_[static_cast<size_t>(row)].save;
    return s >= 0 && static_cast<size_t>(s) < saves_.size() ? s : -1;
}

int32_t FrontEnd::Saves::selected_save(const GuiDialog& d) const {
    const GuiControl* l = d.get("IDC_SAVE_GAME_LIST");
    return l ? row_save(l->selected) : -1;
}

bool FrontEnd::Saves::toggle_save_group(FrontEnd& host, GuiDialog& d, int32_t row) {
    if (row < 0 || static_cast<size_t>(row) >= save_rows_.size() || save_rows_[static_cast<size_t>(row)].save >= 0) return false;
    const std::string path = save_rows_[static_cast<size_t>(row)].group;
    if (std::find(saves_open_.begin(), saves_open_.end(), path) != saves_open_.end()) {
        // closing a group closes the groups inside it too
        std::erase_if(saves_open_, [&path](const std::string& o) {
            return o.compare(0, path.size(), path) == 0 && (o.size() == path.size() || o[path.size()] == kSaveKeySep);
        });
    } else {
        saves_open_.push_back(path);
    }
    const GuiControl* l = d.get("IDC_SAVE_GAME_LIST");
    build_save_rows(host, d, row, l ? l->top : 0);
    return true;
}

void FrontEnd::Saves::refresh_saves(FrontEnd& host) {
    if (!host.gui_) return;
    for (const char* n : {kSave, kLoad})
        if (GuiDialog* d = host.gui_->find(n)) fill_saves(host, *d);
}

void FrontEnd::Saves::apply_eligibility(GuiDialog& d, const SaveEligibilityStatus& status) {
    const SaveEligibility prev = save_state_;
    save_state_ = status.state;
    const bool allowed = save_allowed();
    d.enable("IDC_SAVE_GAME_BUTTON", allowed);
    d.enable("IDC_SAVE_GAME_NAME_EDIT", allowed);
    if (!allowed) {
        d.set_text("IDC_SAVE_GAME_NAME_EDIT", status.text);
    } else if (prev != SaveEligibility::Allowed) {
        const int32_t si = selected_save(d);
        d.set_text("IDC_SAVE_GAME_NAME_EDIT",
                   si >= 0 ? utf8_to_utf32(saves_[static_cast<size_t>(si)].name) : std::u32string{});
    }
}

void FrontEnd::Saves::set_eligibility(FrontEnd& host, SaveEligibilityStatus status) {
    if (!save_open_ || (status.dialog_instance != 0 && status.dialog_instance != dialog_instance_)) return;
    GuiDialog* d = host.gui_ ? host.gui_->find(kSave) : nullptr;
    if (!d) {
        on_save_closed(host);
        return;
    }
    apply_eligibility(*d, status);
}

void FrontEnd::Saves::on_save_closed(FrontEnd& host) {
    if (!save_open_) return;
    save_open_ = false;
    save_state_ = SaveEligibility::Blocked;
    if (host.p_.save_dialog_closed) host.p_.save_dialog_closed(dialog_instance_);
}

void FrontEnd::Saves::describe_request(GuiDialog& d) const {
    d.set_text("IDC_USER_TEXT_STRING_1", utf8_to_utf32(confirm_save_));
    d.show("IDC_USER_TEXT_STRING_1", true);
}

void FrontEnd::Saves::confirm(FrontEnd& host, Question question, std::vector<MenuAction>& out) const {
    MenuAction a = act(question == Question::Overwrite ? MenuAction::Kind::SaveGame : MenuAction::Kind::DeleteSave);
    a.save = confirm_save_;
    out.push_back(std::move(a));
    if (question == Question::Overwrite && ascii_iequals(host.top(), kSave)) host.pop();
}

bool FrontEnd::Saves::handles(std::string_view n) const {
    return ascii_iequals(n, kSave) || ascii_iequals(n, kLoad);
}

void FrontEnd::Saves::setup(FrontEnd& host, GuiDialog& d) {
    const std::string_view n = d.name();
    fill_saves(host, d);
    if (ascii_iequals(n, kSave)) {  // N1 / t09, #1928: async or sync save eligibility
        if (save_open_) on_save_closed(host);
        ++dialog_instance_;
        save_open_ = true;
        save_state_ = SaveEligibility::Blocked;
        SaveEligibilityStatus status;
        if (host.p_.save_eligibility_start) {
            status = host.p_.save_eligibility_start(dialog_instance_);
        } else if (host.p_.save_blocker) {
            std::u32string why = host.p_.save_blocker();
            if (!why.empty()) {
                status.state = SaveEligibility::Blocked;
                status.text = std::move(why);
            }
        }
        apply_eligibility(d, status);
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
            else if (is("IDC_SAVE_GAME_BUTTON") && save_allowed()) {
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
        if (const int32_t si = row_save(e.value); si >= 0 && save_allowed())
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
