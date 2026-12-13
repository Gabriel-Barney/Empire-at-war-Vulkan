#include "menu_dialogs.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <span>
#include <optional>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {
using namespace menu_detail;

namespace {
// [port: Gabriel] each detail option the shipped dialog has as a 0..100 slider is a list of named levels (LevelChoice); the
// shipped slider and the Low / High captions at its ends are hidden, the port's list takes its place.
// The Graphics dialog packs the rows closer (Detail Level above, Anti-Aliasing below): each shipped row title follows its list.
struct AdvLevel {
    const char* slider;
    const char* combo;
    const char* label;  // the shipped row title
    int32_t AdvancedVideoSettings::*field;
    std::span<const LevelChoice> choices;
};
constexpr AdvLevel kAdvLevels[] = {
    {"IDC_PARTICLE_DETAIL_SLIDER", "IDC_PORT_PARTICLE_DETAIL", "IDC_PARTICLE_DETAIL", &AdvancedVideoSettings::particle, kLevels4},
    {"IDC_MESH_DETAIL_SLIDER", "IDC_PORT_MESH_DETAIL", "IDC_MESH_DETAIL", &AdvancedVideoSettings::mesh, kLevels4},
    {"IDC_TEXTURE_MIP_DETAIL_SLIDER", "IDC_PORT_TEXTURE_DETAIL", "IDC_TEXTURE_MIP_LEVEL", &AdvancedVideoSettings::texture, kTextureChoices},
    {"IDC_WATER_DETAIL_SLIDER", "IDC_PORT_WATER_DETAIL", "IDC_WATER_DETAIL_LEVEL", &AdvancedVideoSettings::water, kLevels3},
    {"IDC_SHADER_DETAIL_SLIDER", "IDC_PORT_SHADER_DETAIL", "IDC_SHADER_DETAIL_LEVEL", &AdvancedVideoSettings::shader, kLevels4},
    {"IDC_SHADOW_DETAIL_SLIDER", "IDC_PORT_SHADOW_DETAIL", "IDC_SHADOW_DETAIL", &AdvancedVideoSettings::shadow, kShadowChoices},
    {"IDC_ENVIRONMENT_DETAIL_SLIDER", "IDC_PORT_ENVIRONMENT_DETAIL", "IDC_ENVIRONMENT_DETAIL_TEXT", &AdvancedVideoSettings::environment, kLevels4},
};
// Display (IDD_VIDEO_OPTIONS_DIALOG): the Anti-Aliasing and Detail Level rows (y 240 .. 289) moved to Graphics; the rows
// under them (Gamma, the checks, the display line) close the gap.
constexpr int32_t kDisplayMovedRowsTop = 240, kDisplayMovedRowsEnd = 290, kDisplayRowsBelowEnd = 400;
constexpr float kDisplayRowsUp = 51.0f;  // Gamma takes Anti-Aliasing's row (297 -> 246)
// The Detail Level list's rows: kLevels4's four levels (their names and #45 t08 keys), then Custom (no retail key).
static_assert(std::size(kLevels4) == kQualityCount);
struct AdvCheck {
    const char* id;
    bool AdvancedVideoSettings::*field;
};
constexpr AdvCheck kAdvChecks[] = {
    {"IDC_SOFT_SHADOWS", &AdvancedVideoSettings::soft_shadows},
    {"IDC_HEAT_DISTORTIONS", &AdvancedVideoSettings::heat_distortion},
    {"IDC_BLOOM", &AdvancedVideoSettings::bloom},
};
constexpr float kAdvCheckWidth = 215.0f;  // QA D8 [port]: x 33 .. 248, clear of the combo columns at x 252 and 386
std::u32string value_text(int32_t v) { return ascii32(std::to_string(v)); }
std::u32string fps_text(const GuiManager& gui, int32_t v) { return gui.port_text(ascii32(std::to_string(v) + " fps")); }
// [port: Gabriel] hides a shipped slider and the end captions beside it (Low / Off / Max / High: statics with no id of their
// own, found by their row and by sitting clear of the row's title on the left, which ends well before the slider's start).
void hide_slider(GuiDialog& d, const char* id) {
    const GuiControl* s = d.get(id);
    if (!s || !s->def) return;
    const int32_t x = s->def->x, y = s->def->y;
    d.show(id, false);
    for (size_t i = 0; i < d.size(); ++i) {
        GuiControl& c = d[i];
        if (c.type == GuiGadgetType::Text && c.def && c.def->x >= x - 70 && std::abs(c.def->y - y) <= 4) c.visible = false;
    }
}
// The items of a list of named levels, in the dialog's text path (pseudo-localization, translation).
std::vector<std::u32string> level_items(const GuiManager& gui, std::span<const LevelChoice> choices) {
    std::vector<std::u32string> items;
    for (const LevelChoice& c : choices) items.push_back(text_or_port(gui.text_db(), c.key, c.label));
    return items;
}
// [port: Gabriel 2026-11-13] The Upscaler Quality list's rows for an upscaler: each level's name and that upscaler's ratio
// ("Quality (1.5x)" for FSR, "Quality (1.7x)" for XeSS); the bare names while the upscaler is Off.
std::vector<std::u32string> upscale_quality_items(const GuiManager& gui, int32_t upscaler) {
    std::vector<std::u32string> items = level_items(gui, kUpscaleQualityChoices);
    if (upscaler != kUpscalerFsr && upscaler != kUpscalerXess) return items;
    const auto& ratios = kUpscaleRatioLabels[upscaler == kUpscalerFsr ? 0 : 1];
    for (size_t i = 0; i < items.size() && i < std::size(ratios); ++i) items[i] += U" (" + std::u32string(ratios[i]) + U")";
    return items;
}
// [port: Gabriel 2026-11-13] Graphics: an upscaler (FSR or XeSS) is its own anti-aliasing and picks its own render size, so
// while the Upscaler list names one the Anti-aliasing and Render Scale lists are greyed out (their choices are kept); while it
// says Off the Upscaler Quality list is. The Quality rows show the picked upscaler's ratios.
void enable_upscale_rows(const GuiManager& gui, GuiDialog& d) {
    const GuiControl* up = d.get("IDC_PORT_UPSCALER");
    const int32_t type = up && up->selected >= 0 && static_cast<size_t>(up->selected) < std::size(kUpscalerChoices)
                             ? kUpscalerChoices[static_cast<size_t>(up->selected)].value
                             : kUpscalerOff;
    const bool on = type != kUpscalerOff;
    for (const char* id : {"IDC_PORT_ANTI_ALIASING", "IDC_PORT_ANTI_ALIASING_TEXT", "IDC_PORT_RENDER_SCALE", "IDC_PORT_RENDER_SCALE_TEXT"})
        d.enable(id, !on);
    for (const char* id : {"IDC_PORT_UPSCALE_QUALITY", "IDC_PORT_UPSCALE_QUALITY_TEXT"}) d.enable(id, on);
    if (const GuiControl* q = d.get("IDC_PORT_UPSCALE_QUALITY")) d.set_items("IDC_PORT_UPSCALE_QUALITY", upscale_quality_items(gui, type), q->selected);
}
// The advanced options the player is on now: the host's, else (a host with no advanced provider) the Detail value for all seven.
AdvancedVideoSettings current_advanced(const MenuProviders& p, const VideoSettings& v) {
    if (p.advanced_video) return p.advanced_video();
    AdvancedVideoSettings a;
    set_advanced_detail(a, v.detail);
    return a;
}
// The row a list has selected, when it names one of `count` choices.
std::optional<size_t> picked(const GuiDialog& d, const char* id, size_t count) {
    const GuiControl* c = d.get(id);
    if (!c || c->selected < 0 || static_cast<size_t>(c->selected) >= count) return std::nullopt;
    return static_cast<size_t>(c->selected);
}
// The row of a percent list a stored value shows: the largest choice not above it (a value between rows shows the row below).
size_t percent_row(std::span<const int32_t> choices, int32_t pct) {
    size_t row = 0;
    for (size_t i = 0; i < choices.size(); ++i)
        if (choices[i] <= pct) row = i;
    return row;
}
size_t ui_scale_row(int32_t pct) { return percent_row(kUiScaleChoices, pct); }  // IDC_PORT_UI_SCALE
// The rows of a percent list ("100 %", ...).
std::vector<std::u32string> percent_items(const GuiManager& gui, std::span<const int32_t> choices) {
    std::vector<std::u32string> items;
    for (const int32_t pct : choices) items.push_back(gui.port_text(ascii32(std::to_string(pct) + " %")));
    return items;
}
}  // namespace

void FrontEnd::Video::fill_video(FrontEnd& host, GuiDialog& d) {
    const VideoSettings v = host.p_.video ? host.p_.video() : VideoSettings{};
    d.set_items("IDC_RESOLUTION_LIST", v.resolutions, v.resolution);
    // [port] the list holds every mode at every refresh rate: open it on the current one, kept in range so a mode near
    // the end (the desktop's own, the largest) still fills the list with the sizes below it (QA U10).
    if (const GuiControl* l = d.get("IDC_RESOLUTION_LIST"); l && l->selected > 0) host.gui_->scroll_list_to(d, "IDC_RESOLUTION_LIST", l->selected - 3);
    // [port: Gabriel] the shipped "Run in window" check gives way to the display mode list in its row (WindowMode order).
    d.show("IDC_WINDOWED_MODE", false);
    d.set_items("IDC_PORT_WINDOW_MODE",
                {host.gui_->port_text(U"Fullscreen"), host.gui_->port_text(U"Borderless fullscreen"), host.gui_->port_text(U"Windowed")},
                static_cast<int32_t>(v.window_mode));
    d.set_items("IDC_PORT_UI_SCALE", percent_items(*host.gui_, kUiScaleChoices), static_cast<int32_t>(ui_scale_row(v.ui_scale)));
    // [port: Gabriel 2026-11-13] the shipped "V-sync enabled" check is gone: the V-Sync Mode list's Off row turns it off.
    d.show("IDC_VSYNC_ENABLED", false);
    d.set_checked("IDC_WIDESCREEN", v.widescreen);  // [port: Gabriel 2026-12-08] off: a 4:3 frame stretched across the window (retail); on: the window's own shape
    d.show("IDC_HARDWARE_MOUSE", false);  // [port: Gabriel 2026-11-13] the option is gone: the game always draws its own cursor
    // [port: Gabriel] Display / Graphics split: this dialog is Display. Anti-Aliasing and Detail Level (and the Advanced and
    // Auto Detect buttons) belong to Graphics: their rows are hidden and the rows under them move up into the space.
    d.set_text("IDC_STATIC_MEDIUM", host.gui_->port_text(U"Display"));
    d.show("IDC_ADVANCED", false);
    d.show("IDC_AUTO_DETECT", false);
    for (size_t i = 0; i < d.size(); ++i) {
        GuiControl& c = d[i];
        if (!c.def) continue;
        if (c.def->y >= kDisplayMovedRowsTop && c.def->y < kDisplayMovedRowsEnd) c.visible = false;
        else if (c.def->y >= kDisplayMovedRowsEnd && c.def->y < kDisplayRowsBelowEnd) c.offset.y = kDisplayRowsUp;
    }
    d.set_value("IDC_GAMMA_SLIDER", v.gamma);
    d.set_text("IDC_PORT_GAMMA_VALUE", value_text(v.gamma));
    d.set_text("IDC_DEVICE_DESC_STATIC", v.device);
    d.set_items("IDC_PORT_VSYNC_MODE",
                {host.gui_->port_text(U"Off (no v-sync)"), host.gui_->port_text(U"Standard (FIFO)"),
                 host.gui_->port_text(v.mailbox_available ? U"Low latency (Mailbox)" : U"Mailbox (not on this driver)")},
                v.vsync ? static_cast<int32_t>(v.vsync_mode) + 1 : 0);
    // [port: Gabriel 2026-11-13] Off / Display refresh rate / Custom, the Custom cap picked with the slider under the list.
    d.set_items("IDC_PORT_FRAME_CAP", {text_or_port(host.gui_->text_db(), "TEXT_OFF", U"Off"), host.gui_->port_text(U"Display refresh rate"), host.gui_->port_text(U"Custom")},
                v.frame_cap == 0 ? kFrameCapRowOff : v.frame_cap == kFrameCapDisplay ? kFrameCapRowDisplay : kFrameCapRowCustom);
    const int32_t custom_cap = std::clamp(v.frame_cap > 0 ? v.frame_cap : kFrameCapCustomDefault, kFrameCapCustomMin, kFrameCapCustomMax);
    d.set_range("IDC_PORT_FRAME_CAP_SLIDER", kFrameCapCustomMin, kFrameCapCustomMax);
    d.set_value("IDC_PORT_FRAME_CAP_SLIDER", custom_cap);
    d.set_text("IDC_PORT_FRAME_CAP_VALUE", fps_text(*host.gui_, custom_cap));
    use_ui_font(d, {"IDC_PORT_VSYNC_MODE", "IDC_PORT_FRAME_CAP", "IDC_PORT_WINDOW_MODE", "IDC_PORT_UI_SCALE"});
    for (const char* id : {"IDC_PORT_VSYNC_MODE", "IDC_PORT_FRAME_CAP", "IDC_PORT_WINDOW_MODE"})
        if (GuiControl* combo = d.get(id)) combo->fit_combo_text = true;
    d.set_text("IDC_PORT_DISPLAY_INFO", host.gui_->port_text(v.display_info));
    // t47 [port]: the value column (143..175) sits inside the shipped caption box (41..187):
    // the caption ends where its value starts and is narrowed to fit, or a long one runs under the number.
    for (const char* id : {"IDC_PORT_GAMMA_VALUE"}) {
        const GuiControl* value = d.get(id);
        if (!value || !value->def) continue;
        for (size_t i = 0; i < d.size(); ++i) {
            GuiControl& c = d[i];
            if (c.type != GuiGadgetType::Text || !c.def || &c == value || c.def->w <= 0 || std::abs(c.def->y - value->def->y) > 1) continue;
            if (c.def->x < value->def->x && c.def->x + c.def->w > value->def->x)
                c.scale.x = static_cast<float>(value->def->x - c.def->x - 2) / static_cast<float>(c.def->w);
        }
    }
}

void FrontEnd::Video::fill_advanced_video(FrontEnd& host, GuiDialog& d, const AdvancedVideoSettings& s) {
    // [port: Gabriel] Display / Graphics split: this dialog is Graphics. It holds the Detail Level list (a preset for the seven
    // lists under it) and the Anti-Aliasing list that were in the Video dialog, and the Upscaler / Upscaler Quality lists. The shipped Auto Detect button is removed
    // (Gabriel, 2026-11-13).
    d.set_text("IDC_STATIC_MEDIUM", host.gui_->port_text(U"Graphics"));
    d.show("IDC_AUTO_DETECT", false);
    std::vector<std::u32string> quality;
    for (const LevelChoice& q : kLevels4) quality.push_back(text_or_port(host.gui_->text_db(), q.key, q.label));
    quality.push_back(host.gui_->port_text(U"Custom"));
    d.set_items("IDC_PORT_DETAIL_LEVEL", std::move(quality), static_cast<int32_t>(quality_level(s)));
    const int32_t aa = host.p_.video ? host.p_.video().anti_alias : VideoSettings{}.anti_alias;
    d.set_items("IDC_PORT_ANTI_ALIASING", level_items(*host.gui_, kAntiAliasChoices), static_cast<int32_t>(level_index(kAntiAliasChoices, aa)));
    // [port: Gabriel 2026-11-13] the upscaler type and its quality level, two lists apart from Anti-aliasing
    const VideoSettings vs = host.p_.video ? host.p_.video() : VideoSettings{};
    d.set_items("IDC_PORT_UPSCALER", level_items(*host.gui_, kUpscalerChoices), static_cast<int32_t>(level_index(kUpscalerChoices, vs.upscaler)));
    d.set_items("IDC_PORT_UPSCALE_QUALITY", upscale_quality_items(*host.gui_, vs.upscaler),
                static_cast<int32_t>(level_index(kUpscaleQualityChoices, vs.upscale_quality)));
    use_ui_font(d, {"IDC_PORT_DETAIL_LEVEL", "IDC_PORT_ANTI_ALIASING", "IDC_PORT_UPSCALER", "IDC_PORT_UPSCALE_QUALITY"});
    for (const AdvLevel& l : kAdvLevels) {
        hide_slider(d, l.slider);
        d.set_items(l.combo, level_items(*host.gui_, l.choices), static_cast<int32_t>(level_index(l.choices, s.*l.field)));
        use_ui_font(d, {l.combo});
        const GuiControl* combo = d.get(l.combo);
        if (GuiControl* label = d.get(l.label); label && label->def && combo && combo->def)
            label->offset.y = static_cast<float>(label->def->y - 3 - combo->def->y);  // the shipped title sat 3 below its slider
    }
    for (const AdvCheck& c : kAdvChecks) d.set_checked(c.id, s.*c.field);
    std::vector<std::u32string> af;
    int32_t af_sel = 0;
    for (size_t i = 0; i < std::size(kAnisotropyChoices); ++i) {
        const int32_t a = kAnisotropyChoices[i];
        af.push_back(a == 0 ? host.gui_->port_text(U"Off") : ascii32(std::to_string(a) + "x"));
        if (a == s.anisotropy) af_sel = static_cast<int32_t>(i);
    }
    d.set_items("IDC_PORT_ANISOTROPY", std::move(af), af_sel);
    // [port: Gabriel] Render Scale: the listed percentages; a stored value that is not one of them is listed too (selected).
    std::vector<std::u32string> rs;
    int32_t rs_sel = -1;
    for (size_t i = 0; i < std::size(kRenderScaleChoices); ++i) {
        const int32_t r = kRenderScaleChoices[i];
        rs.push_back(ascii32(std::to_string(r) + (r == 100 ? "% (native)" : "%")));
        if (r == s.render_scale) rs_sel = static_cast<int32_t>(i);
    }
    if (rs_sel < 0) {
        rs.push_back(ascii32(std::to_string(s.render_scale) + "%"));
        rs_sel = static_cast<int32_t>(rs.size() - 1);
    }
    d.set_items("IDC_PORT_RENDER_SCALE", std::move(rs), rs_sel);
    d.set_checked("IDC_PORT_AMBIENT_OCCLUSION", s.ambient_occlusion);
    use_ui_font(d, {"IDC_PORT_ANISOTROPY", "IDC_PORT_RENDER_SCALE"});
    enable_upscale_rows(*host.gui_, d);
    // QA D8 [port]: the check rows are widened up to the combo column, so "Heat Distortion" is not narrowed to fit 152 units.
    for (const AdvCheck& k : kAdvChecks)
        if (GuiControl* c = d.get(k.id); c && c->def->w > 0) c->scale.x = kAdvCheckWidth / static_cast<float>(c->def->w);
}

AdvancedVideoSettings FrontEnd::Video::read_advanced_video(FrontEnd& host, const GuiDialog& d) const {
    AdvancedVideoSettings s = host.p_.advanced_video ? host.p_.advanced_video() : AdvancedVideoSettings{};
    // A list still on the level the stored value falls in keeps that exact value (an older profile's 55 is not rewritten to 75).
    for (const AdvLevel& l : kAdvLevels)
        if (const std::optional<size_t> row = picked(d, l.combo, l.choices.size()); row && *row != level_index(l.choices, s.*l.field))
            s.*l.field = l.choices[*row].value;
    for (const AdvCheck& k : kAdvChecks)
        if (const GuiControl* c = d.get(k.id)) s.*k.field = c->checked;
    if (const auto row = picked(d, "IDC_PORT_ANISOTROPY", std::size(kAnisotropyChoices))) s.anisotropy = kAnisotropyChoices[*row];
    // The extra row of an unlisted stored value (past the choices) keeps that value.
    if (const auto row = picked(d, "IDC_PORT_RENDER_SCALE", std::size(kRenderScaleChoices))) s.render_scale = kRenderScaleChoices[*row];
    if (const GuiControl* c = d.get("IDC_PORT_AMBIENT_OCCLUSION")) s.ambient_occlusion = c->checked;
    return s;
}

// ---- t12: resolution-change confirmation ------------------------------------------------------------------------
void FrontEnd::Video::show_confirm_countdown(FrontEnd& host, GuiDialog& d) {
    const int32_t secs = static_cast<int32_t>(std::ceil(std::max(0.0, res_deadline_ - now_)));
    if (secs == res_shown_) return;
    res_shown_ = secs;
    std::u32string t = host.text_or("TEXT_REVERTING_IN_X_SECONDS", U"Reverting in %d seconds.");
    const std::u32string num = ascii32(std::to_string(secs));
    if (const size_t at = t.find(U"%d"); at != std::u32string::npos) t.replace(at, 2, num);
    d.set_text("IDC_USER_TEXT_STRING_2", t);
}

void FrontEnd::Video::begin_resolution_confirm(FrontEnd& host, const VideoSettings& applied, int32_t previous_resolution, std::vector<MenuAction>& out) {
    res_keep_ = applied;
    res_keep_.unconfirmed = false;
    res_revert_ = res_keep_;
    res_revert_.resolution = previous_resolution;
    MenuAction a = act(MenuAction::Kind::ApplyVideo);  // applied now, stored only when kept
    a.video = applied;
    a.video.unconfirmed = true;
    out.push_back(std::move(a));
    GuiDialog* d = host.push(kResConfirm);
    if (!d) {  // no confirmation box in the script: keep (nothing to ask with)
        end_resolution_confirm(host, true, out);
        return;
    }
    res_confirm_ = true;
    res_deadline_ = now_ + kResolutionConfirmSeconds;
    res_shown_ = -1;
    d->set_text("IDC_CAPTION", host.text_or("TEXT_VIDEO_OPTIONS", U"Video"));
    d->set_text("IDC_USER_TEXT_STRING_1",
                host.text_or("TEXT_RESOLUTION_CHANGED_CONFIRMATION", U"Your screen resolution has been changed.  Do you want to keep these settings?"));
    d->set_text("IDC_DIALOG_BOX_BUTTON_LEFT", host.text_or("TEXT_BUTTON_YES", U"Yes"));
    d->set_text("IDC_DIALOG_BOX_BUTTON_RIGHT", host.text_or("TEXT_BUTTON_NO", U"No"));
    d->show("IDC_USER_TEXT_STRING_3", false);
    show_confirm_countdown(host, *d);
}

void FrontEnd::Video::end_resolution_confirm(FrontEnd& host, bool keep, std::vector<MenuAction>& out) {
    const bool was_open = res_confirm_;
    res_confirm_ = false;
    if (was_open && host.top() == kResConfirm) host.pop();
    MenuAction a = act(MenuAction::Kind::ApplyVideo);
    a.video = keep ? res_keep_ : res_revert_;
    out.push_back(std::move(a));
    if (!keep)  // the video dialog underneath (Apply, not OK) shows the restored selection again
        if (GuiDialog* v = host.gui_->find(kVideo)) {
            v->set_selected("IDC_RESOLUTION_LIST", res_revert_.resolution);
            if (GuiControl* l = v->get("IDC_RESOLUTION_LIST"); l && l->selected > 0) l->top = std::max(0, l->selected - 3);
        }
}

void FrontEnd::Video::tick(FrontEnd& host, double time, std::vector<MenuAction>& out) {
    now_ = time;
    if (video_status_stale_) {  // U9: last frame's Apply has reached the swapchain; the line says what is in use now
        video_status_stale_ = false;
        if (GuiDialog* vd = host.gui_->find(kVideo); vd && host.p_.video) vd->set_text("IDC_PORT_DISPLAY_INFO", host.gui_->port_text(host.p_.video().display_info));
    }
    if (res_confirm_) {  // t12: the countdown runs on the host's wall clock; a vanished dialog or the deadline reverts
        GuiDialog* cd = host.gui_->find(kResConfirm);
        if (!cd || now_ >= res_deadline_) end_resolution_confirm(host, false, out);
        else show_confirm_countdown(host, *cd);
    }
}

void FrontEnd::Video::observe_actions(std::span<const MenuAction> actions) {
    for (const MenuAction& a : actions)
        if (a.kind == MenuAction::Kind::ApplyVideo) video_status_stale_ = true;
}

bool FrontEnd::Video::handles(std::string_view n) const {
    return ascii_iequals(n, kVideo) || ascii_iequals(n, kAdvancedVideo) || ascii_iequals(n, kResConfirm);
}

void FrontEnd::Video::setup(FrontEnd& host, GuiDialog& d) {
    const std::string_view n = d.name();
    if (ascii_iequals(n, kVideo)) {
        fill_video(host, d);
    } else if (ascii_iequals(n, kAdvancedVideo)) {
        fill_advanced_video(host, d, current_advanced(host.p_, host.p_.video ? host.p_.video() : VideoSettings{}));
    }
}

void FrontEnd::Video::event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog;
    if (e.kind == GuiEvent::Kind::Cancel) {
        if (res_confirm_ && ascii_iequals(n, kResConfirm)) {  // Esc = No
            end_resolution_confirm(host, false, out);
            return;
        }
        if (ascii_iequals(n, kResConfirm)) return;  // a late Esc after the dialog already answered
        host.pop();
        return;
    }
    GuiDialog* d = host.gui_->find(n);
    if (e.kind == GuiEvent::Kind::Clicked) {
        const std::string_view c = e.control;
        auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
        if (ascii_iequals(n, kVideo) && d) {
            if (is("IDC_OK") || is("IDC_APPLY")) {
                MenuAction a = act(MenuAction::Kind::ApplyVideo);
                VideoSettings v = host.p_.video ? host.p_.video() : VideoSettings{};
                const int32_t previous_resolution = v.resolution;  // the mode in use now (provider)
                if (const GuiControl* l = d->get("IDC_RESOLUTION_LIST")) v.resolution = l->selected;
                auto val = [&](const char* id, int32_t& o) {
                    if (const GuiControl* x = d->get(id)) o = x->value;
                };
                // Anti-aliasing and the detail level are set in Graphics ([port: Gabriel] Display / Graphics split): kept as they are.
                if (const GuiControl* x = d->get("IDC_PORT_WINDOW_MODE"); x && x->selected >= 0 && static_cast<size_t>(x->selected) < kWindowModeCount)
                    v.window_mode = static_cast<WindowMode>(x->selected);
                // A list left on the row the stored value shows keeps that value (a hand-edited profile's 130 stays 130).
                if (const std::optional<size_t> row = picked(*d, "IDC_PORT_UI_SCALE", std::size(kUiScaleChoices)); row && *row != ui_scale_row(v.ui_scale))
                    v.ui_scale = kUiScaleChoices[*row];
                if (const GuiControl* x = d->get("IDC_WIDESCREEN")) v.widescreen = x->checked;
                // U9: the V-Sync Mode list is the one v-sync setting: row 0 is Off (the mode is remembered while v-sync is off).
                if (const GuiControl* x = d->get("IDC_PORT_VSYNC_MODE"); x && x->selected >= 0 && static_cast<size_t>(x->selected) <= kVsyncModeCount) {
                    v.vsync = x->selected > 0;
                    if (v.vsync) v.vsync_mode = static_cast<VsyncMode>(x->selected - 1);
                }
                if (const GuiControl* x = d->get("IDC_PORT_FRAME_CAP"); x && x->selected == kFrameCapRowOff) v.frame_cap = 0;
                else if (x && x->selected == kFrameCapRowDisplay) v.frame_cap = kFrameCapDisplay;
                else if (const GuiControl* sl = d->get("IDC_PORT_FRAME_CAP_SLIDER"); x && x->selected == kFrameCapRowCustom && sl)
                    v.frame_cap = sl->value;
                val("IDC_GAMMA_SLIDER", v.gamma);
                // t12: a different resolution / refresh rate asks "keep these settings?" first (the Yes answer stores it).
                const bool confirm = v.resolution >= 0 && v.resolution != previous_resolution && !res_confirm_;
                if (confirm) {
                    if (is("IDC_OK")) host.pop();
                    begin_resolution_confirm(host, v, previous_resolution, out);
                    return;
                }
                a.video = std::move(v);
                out.push_back(std::move(a));
                if (is("IDC_OK")) host.pop();
            } else if (is("IDC_CANCEL")) {
                host.pop();
            }
        } else if (ascii_iequals(n, kAdvancedVideo) && d) {
            if (is("IDC_OK") || is("IDC_APPLY")) {
                // [port: Gabriel] Graphics: the Anti-Aliasing, Upscaler and Upscaler Quality lists, when one moved off the stored
                // value's row, store their rows' values (an ApplyVideo with the display settings in force, so nothing else
                // changes); left alone, nothing is sent for them.
                const VideoSettings now = host.p_.video ? host.p_.video() : VideoSettings{};
                VideoSettings next = now;
                const auto take = [&](const char* id, std::span<const LevelChoice> choices, int32_t& field) {
                    if (const std::optional<size_t> row = picked(*d, id, choices.size()); row && *row != level_index(choices, field))
                        field = choices[*row].value;
                };
                take("IDC_PORT_ANTI_ALIASING", kAntiAliasChoices, next.anti_alias);
                take("IDC_PORT_UPSCALER", kUpscalerChoices, next.upscaler);
                take("IDC_PORT_UPSCALE_QUALITY", kUpscaleQualityChoices, next.upscale_quality);
                if (next.anti_alias != now.anti_alias || next.upscaler != now.upscaler || next.upscale_quality != now.upscale_quality) {
                    MenuAction v = act(MenuAction::Kind::ApplyVideo);
                    v.video = std::move(next);
                    out.push_back(std::move(v));
                }
                MenuAction a = act(MenuAction::Kind::ApplyAdvancedVideo);
                a.advanced = read_advanced_video(host, *d);
                d->set_selected("IDC_PORT_DETAIL_LEVEL", static_cast<int32_t>(quality_level(a.advanced)));
                out.push_back(std::move(a));
                if (is("IDC_OK")) host.pop();
            } else if (is("IDC_CANCEL")) {
                host.pop();
            }
        } else if (ascii_iequals(n, kResConfirm) && res_confirm_) {
            if (is("IDC_DIALOG_BOX_BUTTON_LEFT")) end_resolution_confirm(host, true, out);
            else if (is("IDC_DIALOG_BOX_BUTTON_RIGHT")) end_resolution_confirm(host, false, out);
        }
        return;
    }
    if (!d) return;
    if (ascii_iequals(n, kVideo) && e.kind == GuiEvent::Kind::ValueChanged) {  // [port] the value beside the Gamma slider (U8)
        if (e.control == "IDC_GAMMA_SLIDER") d->set_text("IDC_PORT_GAMMA_VALUE", value_text(e.value));
        if (e.control == "IDC_PORT_FRAME_CAP_SLIDER") {  // [port: Gabriel] the custom cap: moving the slider picks Custom
            d->set_text("IDC_PORT_FRAME_CAP_VALUE", fps_text(*host.gui_, e.value));
            d->set_selected("IDC_PORT_FRAME_CAP", kFrameCapRowCustom);
        }
    } else if (ascii_iequals(n, kAdvancedVideo) && e.kind == GuiEvent::Kind::SelectionChanged) {
        // [port: Gabriel] Graphics: a quality level picked in Detail Level sets the seven lists to its preset at once (Custom
        // leaves them); a change in one of the seven moves Detail Level to the level they now make (a mix is Custom).
        if (e.control == "IDC_PORT_DETAIL_LEVEL") {
            if (e.value >= 0 && static_cast<size_t>(e.value) < kQualityCount) {
                AdvancedVideoSettings s = read_advanced_video(host, *d);
                set_advanced_detail(s, kQualityPresets[static_cast<size_t>(e.value)]);
                for (const AdvLevel& l : kAdvLevels) d->set_selected(l.combo, static_cast<int32_t>(level_index(l.choices, s.*l.field)));
            }
        } else if (std::any_of(std::begin(kAdvLevels), std::end(kAdvLevels), [&](const AdvLevel& l) { return e.control == l.combo; })) {
            d->set_selected("IDC_PORT_DETAIL_LEVEL", static_cast<int32_t>(quality_level(read_advanced_video(host, *d))));
        } else if (e.control == "IDC_PORT_UPSCALER") {
            enable_upscale_rows(*host.gui_, *d);
        }
    }
}

}  // namespace alamo::ui
