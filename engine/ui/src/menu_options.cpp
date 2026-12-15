#include "alamo/ui/option_fields.hpp"
#include "menu_dialogs.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"

namespace alamo::ui {
using namespace option;
using namespace menu_detail;

namespace {
float to01(int32_t v) { return static_cast<float>(std::clamp(v, 0, 100)) / 100.0f; }
int32_t to100(float v) { return static_cast<int32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 100.0f)); }
}  // namespace

void FrontEnd::Options::fill_audio(GuiDialog& d, const AudioVolumes& v) {
    for (const auto& row : kVolumes) d.set_value(row.id, to100(v.*row.field));
    d.set_checked(kSubtitles.id, kSubtitles(v));
    d.set_items("IDC_AUDIO_3D_TECHNOLOGY_COMBOBOX", {U"miniaudio"}, 0);  // [port] one backend
}

AudioVolumes FrontEnd::Options::read_audio(const GuiDialog& d) const {
    AudioVolumes v = audio_before_;
    for (const auto& row : kVolumes)
        if (const auto* c = d.get(row.id)) v.*row.field = to01(c->value);
    if (const auto* c = d.get(kSubtitles.id)) kSubtitles(v) = c->checked;
    return v;
}

void FrontEnd::Options::fill_gameplay(GuiDialog& d, const GameplaySettings& g) {
    gameplay_before_ = g;
    for (const auto& row : kGameplaySliders) {
        row(gameplay_before_) = std::clamp(row(g), 0, 100);
        d.set_range(row.id, 0, 100 / row.step);
        d.set_value(row.id, slider_position(row(g), row.step));
    }
    for (const auto& row : kGameplayChecks) d.set_checked(row.id, g.*row.field);
    d.set_checked(kDifficulty.radios[std::clamp(g.*kDifficulty.field, 0, 2)], true);
    // the radios keep their empty .rc captions; IDC_RADIO_BLANK / 2 / 3 next to them carry the difficulty names.
}

GameplaySettings FrontEnd::Options::read_gameplay(FrontEnd& host, const GuiDialog& d) const {
    GameplaySettings g = gameplay_before_;
    // Keep the saved percentage if an older profile opens at the same speed.
    for (const auto& row : kGameplaySliders)
        if (const auto* c = d.get(row.id); c && slider_position(row(g), row.step) != c->value) row(g) = c->value * row.step;
    for (const auto& row : kGameplayChecks)
        if (const auto* c = d.get(row.id)) g.*row.field = c->checked;
    g.*kDifficulty.field = host.difficulty_of(d);
    return g;
}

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
