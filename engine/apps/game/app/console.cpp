#include "console.hpp"

#include <algorithm>

#include "alamo/core/log_file.hpp"

namespace alamo_game_app {
namespace {

std::string_view trim(std::string_view s) {
    const size_t start = s.find_first_not_of(" \t");
    return start == s.npos ? std::string_view{} : s.substr(start, s.find_last_not_of(" \t") - start + 1);
}

std::string_view word(std::string_view& s) {
    const auto first = s.substr(0, s.find_first_of(" \t"));
    s = trim(s.substr(first.size()));
    return first;
}

}  // namespace

Console::Console() {
    toggle("console", "Show the developer console (grave accent)", open_);
    command("help", "[name] Show commands and settings", [this](std::string_view name, std::string& text) {
        for (const auto& e : entries_) {
            if (!name.empty() && name != e.name) continue;
            text += e.name;
            if (e.type == Type::Boolean) text += e.initial ? " [on/off, default on]" : " [on/off, default off]";
            text += "  " + e.help + "\n";
        }
        return !text.empty();
    });
    command("log", "<channel> <trace|debug|info|warn|error> Set log level", [](std::string_view args, std::string& text) {
        const auto channel = word(args);
        if (channel.empty() || channel.find_first_of("=,") != channel.npos || args.find(',') != args.npos) return false;
        text = std::string(channel) + "=" + std::string(args);
        return alamo::log::set_file_levels(text);
    }, Flag::Logging);
}

void Console::command(std::string name, std::string help, Action action, Flag flag) {
    entries_.push_back({std::move(name), std::move(help), Type::Command, flag, false, std::move(action)});
}

void Console::toggle(std::string name, std::string help, bool& value) {
    toggle(std::move(name), std::move(help), [&value] { return value; }, [&value](bool v) { value = v; });
}

void Console::toggle(std::string name, std::string help, std::function<bool()> get, std::function<void(bool)> set) {
    entries_.push_back({name, std::move(help), Type::Boolean, Flag::Display, get(),
        [name, get, set](std::string_view args, std::string& text) {
            if (args == "on" || args == "off") set(args == "on");
            else if (!args.empty()) return false;
            text = name + (get() ? " on" : " off");
            return true;
        }});
}

bool Console::execute(std::string_view line) {
    scroll_ = 0;
    response_.clear();
    line = trim(line);
    const auto name = word(line);
    for (const auto& e : entries_) {
        if (name != e.name) continue;
        if (e.run(line, response_)) return true;
        if (e.flag == Flag::Cheat && !response_.empty()) return false;
        response_ = "Usage: " + e.name + (e.type == Type::Boolean ? " [on/off] " : " ") + e.help;
        return false;
    }
    response_ = "Unknown command: " + std::string(name);
    return false;
}

void Console::complete() {
    response_.clear();
    std::string prefix;
    for (const auto& e : entries_) {
        if (!e.name.starts_with(line_)) continue;
        if (response_.empty()) prefix = e.name;
        else while (!e.name.starts_with(prefix)) prefix.pop_back();
        response_ += e.name + "  " + e.help + "\n";
    }
    if (!response_.empty()) line_ = prefix;
    scroll_ = 0;
}

void Console::input(alamo::ui::InputFrame& frame, std::u32string& typed) {
    using namespace alamo::ui;
    const auto& keys = frame.keys_pressed;
    constexpr uint32_t grave = 0xc0;
    if (keys.test(grave)) open_ = !open_;
    else if (!open_) {
        for (size_t i = 0; i < held_.w.size(); ++i) {
            held_.w[i] &= frame.keys_down.w[i];
            frame.keys_down.w[i] &= ~held_.w[i];
            frame.keys_pressed.w[i] &= ~held_.w[i];
        }
        return;
    } else if (keys.test(vk::kEscape)) open_ = false;
    else if (keys.test(vk::kUp) || keys.test(vk::kDown)) {
        if (keys.test(vk::kUp) && cursor_ > 0) --cursor_;
        if (keys.test(vk::kDown) && cursor_ < history_.size()) ++cursor_;
        line_ = cursor_ < history_.size() ? history_[cursor_] : "";
    } else if (keys.test(vk::kTab)) complete();
    else if (keys.test(vk::kPageUp)) scroll_ = std::min<size_t>(scroll_ + 5, 200 + entries_.size());
    else if (keys.test(vk::kPageDown)) scroll_ -= std::min<size_t>(scroll_, 5);
    else {
        if (keys.test(vk::kBack) && !line_.empty()) line_.pop_back();
        for (char32_t c : typed)
            if (c >= 32 && c <= 126 && line_.size() < 256) line_ += static_cast<char>(c);
        if (keys.test(vk::kReturn) && !line_.empty()) {
            execute(line_);
            if (history_.size() == 64) history_.erase(history_.begin());
            history_.push_back(line_);
            cursor_ = history_.size();
            line_.clear();
        }
    }
    held_ = frame.keys_down;
    frame.keys_pressed = {};
    frame.keys_down = {};
    typed.clear();
}

}  // namespace alamo_game_app
