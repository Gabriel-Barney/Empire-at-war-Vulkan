#pragma once

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "alamo/core/json.hpp"
#include "alamo/core/utf8.hpp"
#include "skirmish_verdict.hpp"

namespace alamo_headless {

// The opt-in tool document carries the same counters as the console, even if no battle finished.
struct SkirmishResult : SkirmishVerdict {
    uint64_t ticks = 0, rejected = 0, final_crc = 0;
    size_t decisions = 0;
    std::vector<std::string> other_errors;
    struct Fielded {
        std::string type;
        uint32_t count;
        double walked;
    };
    std::vector<Fielded> fielded;

    std::string json(bool expect_end, unsigned long limit) const {
        char crc[17];
        std::snprintf(crc, sizeof crc, "%016" PRIx64, final_crc);
        using alamo::json::Json;
        // Mod strings can mix valid UTF-8 with single legacy bytes (docs/MODS.md).
        const auto text = [](std::string_view s) {
            std::string utf8;
            for (size_t i = 0; i < s.size();) {
                if (const size_t n = alamo::utf8_sequence(s, i)) {
                    utf8.append(s.substr(i, n));
                    i += n;
                } else alamo::append_utf8(utf8, static_cast<unsigned char>(s[i++]));
            }
            return Json::string(std::move(utf8));
        };
        Json doc = Json::object();
        doc.set("schema", Json::string("alamo.skirmish"));
        doc.set("version", Json::number(1));
        doc.set("ticks", Json::number(static_cast<double>(ticks)));
        doc.set("orders", Json::number(static_cast<double>(orders)));
        doc.set("rejected", Json::number(static_cast<double>(rejected)));
        doc.set("decisions", Json::number(static_cast<double>(decisions)));
        doc.set("final_crc", Json::string(crc));
        doc.set("lua_errors", Json::number(static_cast<double>(lua_errors)));
        doc.set("retail_lua_errors", Json::number(static_cast<double>(retail_lua_errors)));
        Json end;
        if (battle) {
            end = Json::object();
            end.set("winner", battle->winner ? text(*battle->winner) : Json{});
            end.set("victory", Json::string(battle->victory_name()));
            end.set("frames", Json::number(battle->frames));
            end.set("starbase_lost", Json::boolean(battle->starbase_lost));
        }
        doc.set("battle", std::move(end));
        if (expect_end) doc.set("ended", Json::boolean(ended_before(limit)));
        Json errors = Json::array();
        for (const auto& error : other_errors) errors.push(text(error));
        doc.set("lua_texts", std::move(errors));
        Json units = Json::array();
        for (const auto& f : fielded) {
            Json row = Json::array();
            row.push(text(f.type));
            row.push(Json::number(f.count));
            row.push(Json::number(std::nearbyint(f.walked)));
            units.push(std::move(row));
        }
        doc.set("fielded", std::move(units));
        return doc.to_text();
    }
};

}  // namespace alamo_headless
