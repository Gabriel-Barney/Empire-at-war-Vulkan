#pragma once
#include <future>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "alamo/game/mod_check.hpp"
#include "alamo/vfs/mod_registry.hpp"

namespace alamo::game {

// One report at a time. An empty row id means the base game, including when queued.
class ModPicker {
public:
    std::string game_root;
    std::vector<std::string> workshop_libraries;
    vfs::ModCatalog catalog;

    struct Result {
        std::string id;
        ModCheckReport report;
    };
    // Empty string selects the base game. No value means the running mod is not listed.
    std::optional<std::string> active_row(const std::vector<std::string>& args) const;
    void check(const std::string& id);
    std::optional<Result> poll();
    void remember(const std::string& id, const ModCheckReport& report);
    // A refused mod has no launch. The base game launches with an empty argument list.
    std::optional<std::vector<std::string>> launch_args(const std::string& id) const;

private:
    std::future<ModCheckReport> running_;
    std::string current_;
    std::optional<std::string> next_;
    std::map<std::string, std::vector<std::string>> checked_;
};

}  // namespace alamo::game
