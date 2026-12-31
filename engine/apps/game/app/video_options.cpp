#include "game_display.hpp"

#include "alamo/game/host_text.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/option_fields.hpp"

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace alamo::game {
namespace {
using namespace ui::option;
using Display = VideoFields<VideoProfile>;

struct Choice {
    std::string value;
    std::string label;
    std::optional<int32_t> from = {};  // lower bound of a detail level in a slider-era profile
};
using Choices = std::vector<Choice>;

Choices named(std::span<const ui::LevelChoice> levels, const char* (*name)(int32_t)) {
    Choices result;
    for (const auto& level : levels) result.push_back({name(level.value), ui::utf32_to_utf8(level.label)});
    return result;
}

Choices numbers(std::span<const int32_t> values, std::string_view suffix) {
    Choices result;
    for (int32_t v : values) {
        const auto value = std::to_string(v);
        result.push_back({value, v == 0 ? "Off" : value + std::string(suffix)});
    }
    return result;
}

// The profile and the launcher's document visit the same rows in file order.
// Defaults and choices use the profile's spelling, including 0 and 1 for booleans.
struct Option {
    const char* key;
    const char* group;
    const char* kind;
    std::string value;
    Choices levels = {};
};

template <class Emit>
void visit_options(const VideoProfile& p, Emit emit) {
    emit(Option{kResolution.width, "display", "integer", std::to_string(p.mode.width)});
    emit(Option{kResolution.height, "display", "integer", std::to_string(p.mode.height)});
    emit(Option{kResolution.hz, "display", "integer", std::to_string(p.mode.hz)});
    emit(Option{Display::sync.key, "display", "bool", Display::sync(p) ? "1" : "0"});
    emit(Option{Display::syncMode.key, "display", "choice", Display::syncMode(p) == ui::VsyncMode::Mailbox ? "mailbox" : "fifo",
                {{"fifo", "Standard (FIFO)"}, {"mailbox", "Low latency (mailbox)"}}});
    Choices modes;
    for (auto mode : kWindowModes)
        modes.push_back({window_mode_name(mode), window_mode_name(mode)});
    emit(Option{Display::window.key, "display", "choice", window_mode_name(Display::window(p)), std::move(modes)});
    emit(Option{Display::scale.key, "display", "choice", std::to_string(Display::scale(p)), numbers(ui::kUiScaleChoices, "%")});
    emit(Option{Display::wide.key, "display", "bool", Display::wide(p) ? "1" : "0"});
    Choices caps = {{"0", "No cap"}, {std::to_string(ui::kFrameCapDisplay), "Display refresh rate"}};
    for (int fps : {30, 60, 90, 120, 144, 165, 240}) caps.push_back({std::to_string(fps), std::to_string(fps) + " fps"});
    emit(Option{Display::cap.key, "display", "choice", std::to_string(Display::cap(p)), std::move(caps)});
    emit(Option{Display::detail.key, "quality", "mean", std::to_string(Display::detail(p))});
    emit(Option{Display::gamma.key, "image", "integer", std::to_string(Display::gamma(p))});
    emit(Option{Display::aa.key, "image", "choice", aa_mode_name(Display::aa(p)), named(ui::kAntiAliasChoices, aa_mode_name)});
    emit(Option{Display::upscaler.key, "image", "choice", upscaler_name(Display::upscaler(p)), named(ui::kUpscalerChoices, upscaler_name)});
    emit(Option{Display::quality.key, "image", "choice", upscale_quality_name(Display::quality(p)),
                named(ui::kUpscaleQualityChoices, upscale_quality_name)});
    Choices anchors;
    for (auto anchor : kOverlayAnchors) anchors.push_back({overlay_anchor_name(anchor), overlay_anchor_name(anchor)});
    emit(Option{kOverlayAnchorKey, "display", "choice", overlay_anchor_name(p.overlay_anchor), std::move(anchors)});
    for (const auto& row : kAdvLevels) {
        Choices levels;
        for (const auto& l : row.choices) levels.push_back({std::to_string(l.value), ui::utf32_to_utf8(l.label), l.from});
        emit(Option{row.key, "quality", "detail", std::to_string(p.advanced.*row.field), std::move(levels)});
    }
    emit(Option{kAnisotropy.key, "image", "choice", std::to_string(kAnisotropy(p.advanced)), numbers(ui::kAnisotropyChoices, "x")});
    emit(Option{kRenderScale.key, "image", "choice", std::to_string(kRenderScale(p.advanced)), numbers(ui::kRenderScaleChoices, "%")});
    const auto check = [&](const AdvCheck& row) { emit(Option{row.key, "effects", "bool", row(p.advanced) ? "1" : "0"}); };
    for (const auto& row : kAdvChecks) check(row);
    check(kAmbient);
}

void write_choices(std::ostream& out, const Choices& choices) {
    out << '[';
    bool first = true;
    for (const auto& c : choices) {
        if (!first) out << ", ";
        first = false;
        out << "{\"value\": " << std::quoted(c.value) << ", \"label\": " << std::quoted(c.label);
        if (c.from) out << ", \"from\": " << *c.from;
        out << '}';
    }
    out << ']';
}
}  // namespace

bool save_video_profile(const std::string& path, const VideoProfile& p) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(game::host_path(path).parent_path(), ec);
    std::ofstream f(game::host_path(path), std::ios::trunc);  // #137: a UTF-8 path
    if (!f) return false;
    f << "# alamo_game video options (written by the Video / Advanced video dialogs)\n";
    visit_options(p, [&](const Option& row) { f << row.key << '=' << row.value << '\n'; });
    return static_cast<bool>(f);
}

#ifdef ALAMO_DEV_TOOLS
json::Json video_profile_json(const VideoProfile& p) {
    auto options = json::Json::object();
    visit_options(p, [&](const Option& row) { options.set(row.key, json::Json::string(row.value)); });
    return options;
}
#endif

std::string video_options_json() {
    std::ostringstream out;
    out << "{\n  \"schema\": \"alamo.video_options\",\n  \"version\": 1,\n  \"options\": [";
    bool first = true;
    visit_options(VideoProfile{}, [&](const Option& row) {
        out << (first ? "\n    " : ",\n    ") << "{\"key\": " << std::quoted(row.key) << ", \"group\": " << std::quoted(row.group)
            << ", \"kind\": " << std::quoted(row.kind) << ", \"default\": " << std::quoted(row.value) << ", \"levels\": ";
        first = false;
        write_choices(out, row.levels);
        out << '}';
    });
    out << "\n  ],\n  \"presets\": ";
    Choices presets;
    for (int32_t value : ui::kQualityPresets)
        presets.push_back({std::to_string(value), ui::utf32_to_utf8(ui::kLevels4[ui::level_index(ui::kLevels4, value)].label)});
    write_choices(out, presets);
    out << "\n}\n";
    return out.str();
}
}  // namespace alamo::game
