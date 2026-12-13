#include "menu_dialogs.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"

namespace alamo::ui {
using namespace menu_detail;

bool FrontEnd::Options::handles(std::string_view n) const {
    return ascii_iequals(n, kAudio) || ascii_iequals(n, kGameplay);
}

void FrontEnd::Options::setup(FrontEnd& host, GuiDialog& d) {
    const std::string_view n = d.name();
    if (ascii_iequals(n, kAudio)) {
        audio_before_ = host.p_.audio ? host.p_.audio() : AudioVolumes{};
        fill_audio(d, audio_before_);
    } else if (ascii_iequals(n, kGameplay)) {
        fill_gameplay(d, host.p_.gameplay ? host.p_.gameplay() : GameplaySettings{});
    }
}

void FrontEnd::Options::event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog;
    if (e.kind == GuiEvent::Kind::Cancel) {
        if (ascii_iequals(n, kAudio)) {
            out.push_back(act(MenuAction::Kind::PreviewAudio));
            out.back().audio = audio_before_;
            out.push_back(act(MenuAction::Kind::StopAudioTest));  // #62 t01: dialog event 0 -> 0x81bd0
        }
        host.pop();
        return;
    }
    GuiDialog* d = host.gui_->find(n);
    if (e.kind == GuiEvent::Kind::Clicked) {
        const std::string_view c = e.control;
        auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
        if (ascii_iequals(n, kAudio) && d) {
            if (is("IDC_OK")) {
                MenuAction a = act(MenuAction::Kind::ApplyAudio);
                a.audio = read_audio(*d);
                out.push_back(std::move(a));
                out.push_back(act(MenuAction::Kind::StopAudioTest));  // #62 t01: 0x81c20 IDC_OK -> 0x81bd0
                host.pop();
            } else if (is("IDC_CANCEL")) {
                MenuAction a = act(MenuAction::Kind::PreviewAudio);
                a.audio = audio_before_;
                out.push_back(std::move(a));
                out.push_back(act(MenuAction::Kind::StopAudioTest));  // #62 t01: 0x81c20 IDC_CANCEL -> 0x81bd0
                host.pop();
            } else if (is("IDC_RESTORE_DEFAULT")) {
                fill_audio(*d, AudioVolumes{});
                MenuAction a = act(MenuAction::Kind::PreviewAudio);
                a.audio = read_audio(*d);
                out.push_back(std::move(a));
            }
        } else if (ascii_iequals(n, kGameplay) && d) {
            if (is("IDC_BUTTON_ACCEPT")) {
                MenuAction a = act(MenuAction::Kind::ApplyGameplay);
                a.gameplay = read_gameplay(host, *d);
                out.push_back(std::move(a));
                host.pop();
            } else if (is("IDC_CANCEL_BUTTON")) {
                host.pop();
            } else if (is("IDC_DEFAULTS_BUTTON")) {
                fill_gameplay(*d, GameplaySettings{});
            }
        }
        return;
    }
    if (!d) return;
    if (ascii_iequals(n, kAudio) && e.kind == GuiEvent::Kind::ValueChanged) {
        MenuAction a = act(MenuAction::Kind::PreviewAudio);
        a.audio = read_audio(*d);
        out.push_back(std::move(a));
    } else if (ascii_iequals(n, kAudio) && e.kind == GuiEvent::Kind::SliderReleased) {
        // #62 t01 (0x81c20, dialog event 5 [H]): the released SFX / dialog volume slider plays its test sound
        if (e.control == "IDC_SLIDER_SOUND_EFFECTS_VOLUME") out.push_back(act(MenuAction::Kind::TestAudioSfx));
        else if (e.control == "IDC_SLIDER_DIALOG_VOLUME") out.push_back(act(MenuAction::Kind::TestAudioSpeech));
    }
}

}  // namespace alamo::ui
