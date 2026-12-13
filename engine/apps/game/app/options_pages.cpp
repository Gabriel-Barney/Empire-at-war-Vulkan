#include "alamo/ui/option_fields.hpp"
// alamo_game host, the options pages' load / save and setup conversions (options_pages.hpp).
#include "options_pages.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <istream>
#include <ostream>

namespace alamo::game {
using namespace ui::option;

namespace {

std::string trim(std::string t) {
    while (!t.empty() && (t.back() == ' ' || t.back() == '\r' || t.back() == '\t')) t.pop_back();
    size_t b = 0;
    while (b < t.size() && (t[b] == ' ' || t[b] == '\t')) ++b;
    return t.substr(b);
}


}  // namespace

OptionsKeys OptionsKeys::parse(std::istream& in) {
    OptionsKeys k;
    for (std::string line; std::getline(in, line);) {
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        k.kv_[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return k;
}

const std::string* OptionsKeys::find(std::string_view key) const {
    const auto it = kv_.find(key);
    return it != kv_.end() && !it->second.empty() ? &it->second : nullptr;
}

std::optional<bool> OptionsKeys::flag(std::string_view key) const {
    const std::string* v = find(key);
    if (!v) return std::nullopt;
    return *v == "1" || *v == "true" || *v == "on";
}

std::optional<int32_t> OptionsKeys::integer(std::string_view key) const {
    const std::string* v = find(key);
    if (!v) return std::nullopt;
    return static_cast<int32_t>(std::strtol(v->c_str(), nullptr, 10));
}

std::optional<float> OptionsKeys::real(std::string_view key) const {
    const std::string* v = find(key);
    if (!v) return std::nullopt;
    return std::strtof(v->c_str(), nullptr);
}

std::string options_real(float v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.4f", static_cast<double>(v));
    return buf;
}

// ---- Audio ----
void AudioPage::load(const OptionsKeys& k, Settings& s) {
    for (const auto& e : kVolumes)
        if (const auto v = k.real(e.key)) s.*e.field = std::clamp(*v, 0.0f, 1.0f);
    if (const auto v = k.flag(kSubtitles.key)) kSubtitles(s) = *v;
}
void AudioPage::save(std::ostream& out, const Settings& s) {
    for (const auto& e : kVolumes) out << e.key << "=" << options_real(s.*e.field) << "\n";
    out << kSubtitles.key << "=" << (kSubtitles(s) ? 1 : 0) << "\n";
}

// ---- Gameplay ----
void GameplayPage::load(const OptionsKeys& k, Settings& s) {
    for (const auto& e : kGameplaySliders)
        if (const auto v = k.integer(e.key)) s.*e.field = *v;
    s.*kDifficulty.field = std::clamp(k.integer(kDifficulty.key).value_or(s.*kDifficulty.field), 0, 2);
    for (const auto& e : kGameplayChecks)
        if (const auto v = k.flag(e.key)) s.*e.field = *v;
}
void GameplayPage::save(std::ostream& out, const Settings& s) {
    for (const auto& e : kGameplaySliders) out << e.key << "=" << s.*e.field << "\n";
    out << kDifficulty.key << "=" << s.*kDifficulty.field << "\n";
    for (const auto& e : kGameplayChecks) out << e.key << "=" << (s.*e.field ? 1 : 0) << "\n";
}

// ---- Camera and controls ----
void CameraPage::load(const OptionsKeys& k, Settings& s) {
    for (const auto& row : kFov)
        if (const auto v = k.real(row.key)) s.camera.*row.field = std::clamp(*v, row.low, row.high);
    if (const auto v = k.flag("tactical_fov_set")) s.tactical_fov_set = *v;
    if (const std::string* v = k.find(kQueue.key)) kQueue(s.camera) = static_cast<uint8_t>(std::strtoul(v->c_str(), nullptr, 10) & 0xFFu);
    for (const auto& row : kCameraChecks)
        if (const auto v = k.flag(row.key)) s.camera.*row.field = *v;
    if (const std::string* v = k.find(kCameraMode.key)) {
        if (*v == "tactical360" || *v == "1") kCameraMode(s.camera) = ui::TacticalCameraMode::Tactical360;
        else if (*v == "current" || *v == "0") kCameraMode(s.camera) = ui::TacticalCameraMode::CurrentControls;
        else if (*v == "classic" || *v == "2") kCameraMode(s.camera) = ui::TacticalCameraMode::ClassicRetail;  // #1185
    }
    if (const auto v = k.flag(kChord.key)) kChord(s.camera) = *v;
    if (const auto v = k.flag("fleet_cohesion")) s.camera.fleet_cohesion = *v;  // #157
}
void CameraPage::save(std::ostream& out, const Settings& s) {
    for (const auto& row : kFov) out << row.key << "=" << options_real(s.camera.*row.field) << "\n";
    out << "tactical_fov_set=" << (s.tactical_fov_set ? 1 : 0) << "\n";
    out << kQueue.key << "=" << static_cast<unsigned>(kQueue(s.camera)) << "\n";
    for (const auto& row : kCameraChecks) out << row.key << "=" << (s.camera.*row.field ? 1 : 0) << "\n";
    const ui::TacticalCameraMode m = kCameraMode(s.camera);
    out << kCameraMode.key << "="
        << (m == ui::TacticalCameraMode::Tactical360 ? "tactical360" : m == ui::TacticalCameraMode::ClassicRetail ? "classic" : "current")
        << "\n";
    out << kChord.key << "=" << (kChord(s.camera) ? 1 : 0) << "\n";
    out << "fleet_cohesion=" << (s.camera.fleet_cohesion ? 1 : 0) << "\n";  // #157
}

// ---- Keyboard ----
void KeysPage::load(const OptionsKeys& k, Settings& s) {
    for (const auto& [key, v] : k.all())
        if (key.size() > kKeyPrefix.size() && std::string_view(key).substr(0, kKeyPrefix.size()) == kKeyPrefix && !v.empty())
            s[key.substr(kKeyPrefix.size())] = static_cast<int32_t>(std::strtol(v.c_str(), nullptr, 10));
}
void KeysPage::save(std::ostream& out, const Settings& s) {
    for (const auto& [key, v] : s) out << kKeyPrefix << key << "=" << v << "\n";
}

// ---- Skirmish staging slot ----
void SkirmishSlotPage::load(const OptionsKeys& k, Settings& s) {
    if (const std::string* v = k.find("skirmish_faction")) s.faction = *v;
    if (const auto v = k.integer("skirmish_colour")) s.colour = std::clamp(*v, -1, 8);
}
void SkirmishSlotPage::save(std::ostream& out, const Settings& s) {
    if (!s.faction.empty()) out << "skirmish_faction=" << s.faction << "\n";
    if (s.colour >= 0) out << "skirmish_colour=" << s.colour << "\n";
}

// ---- Game setup pages ----
CampaignOptions CampaignOptionsPage::session_options(const Settings& s) {
    CampaignOptions o;
    if (!s.set) return o;
    o.set = true;
    o.credits = s.credits;
    o.start_tech = s.start_tech;
    o.max_tech = s.max_tech;
    o.auto_resolve = s.auto_resolve;
    o.random_events = s.random_events;
    return o;
}

sim::BattleConfig::SkirmishOptions SkirmishOptionsPage::battle_options(const Settings& s) {
    sim::BattleConfig::SkirmishOptions o;
    if (!s.set) return o;
    o.set = true;
    o.credits = std::max(0, s.credits);
    o.win_condition = static_cast<uint8_t>(std::clamp(s.win_condition, 0, 0xff));
    o.heroes = s.heroes;
    o.starting_units = s.starting_units;
    o.super_weapons = s.super_weapons;
    o.prebuilt_base = s.prebuilt_base;
    return o;
}

}  // namespace alamo::game
