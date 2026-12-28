#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/ui/input.hpp"

namespace alamo_game_app {

class Console {
public:
    using Action = std::function<bool(std::string_view, std::string&)>;
    enum class Type { Command, Boolean };
    enum class Flag { Display, Logging, Cheat };
    struct Entry {
        std::string name, help;
        Type type;
        Flag flag;
        bool initial;
        Action run;
    };

    Console();
    Console(const Console&) = delete;
    Console& operator=(const Console&) = delete;
    void command(std::string name, std::string help, Action action, Flag flag = Flag::Display);
    void toggle(std::string name, std::string help, bool& value);
    void toggle(std::string name, std::string help, std::function<bool()> get, std::function<void(bool)> set);
    bool execute(std::string_view line);
    void input(alamo::ui::InputFrame& frame, std::u32string& typed);
    bool open() const { return open_; }
    const std::string& response() const { return response_; }
    const std::string& line() const { return line_; }
    size_t scroll() const { return scroll_; }

private:
    void complete();
    std::vector<Entry> entries_;
    std::vector<std::string> history_;
    size_t cursor_ = 0, scroll_ = 0;
    bool open_ = false;
    alamo::ui::KeySet held_;
    std::string line_, response_;
};

}  // namespace alamo_game_app
