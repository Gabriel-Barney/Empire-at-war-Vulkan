#pragma once
#ifdef ALAMO_DEV_TOOLS

#include <charconv>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "alamo/core/ascii.hpp"
#include "alamo/terrain/ted.hpp"

namespace alamo::game {

inline std::string environment_list(std::span<const terrain::Environment> environments) {
    std::string list = "Environments:";
    if (environments.empty()) list += " none";
    for (size_t i = 0; i < environments.size(); ++i)
        list += "\n" + std::to_string(i) + " " + environments[i].name;
    return list;
}

inline std::optional<int32_t> find_environment(std::span<const terrain::Environment> environments,
                                               std::string_view selector, std::string& error) {
    if (!selector.empty()) {
        uint32_t index = 0;
        const char* end = selector.data() + selector.size();
        const auto parsed = std::from_chars(selector.data(), end, index);
        if (parsed.ec == std::errc{} && parsed.ptr == end && index < environments.size()) return static_cast<int32_t>(index);
        for (size_t i = 0; i < environments.size(); ++i)
            if (ascii_iequals(selector, environments[i].name)) return static_cast<int32_t>(i);
    }
    error = "Unknown environment '" + std::string(selector) + "'\n" + environment_list(environments);
    return std::nullopt;
}

inline bool environment_command(std::span<const terrain::Environment> environments, uint32_t active,
                                std::string_view args, std::string& reply, const std::function<bool(int32_t)>& submit) {
    if (args.empty()) {
        reply = active < environments.size() ? "Active: " + std::to_string(active) + " " + environments[active].name
                                             : "Active: none";
        reply += "\n" + environment_list(environments);
        return true;
    }
    const auto index = find_environment(environments, args, reply);
    if (!index) return false;
    if (!submit(*index)) {
        reply = "Command refused";
        return false;
    }
    reply = "Environment " + std::to_string(*index) + " queued. Using cheats marks the session.";
    return true;
}

}  // namespace alamo::game
#endif
