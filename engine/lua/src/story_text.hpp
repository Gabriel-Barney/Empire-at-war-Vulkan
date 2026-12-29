// Text of story event and reward parameters: numbers and name lists.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/lua/story_model.hpp"

namespace alamo::lua {

// Strict decimal number (whole string). Locale: the engine runs in the "C" locale.
inline bool parse_number(std::string_view s, double& out) {
    s = ascii_trim(s);
    if (s.empty() || s.size() > 63) return false;
    char buf[64];
    s.copy(buf, s.size());
    buf[s.size()] = 0;
    char* end = nullptr;
    out = std::strtod(buf, &end);
    return end == buf + s.size();
}

// atoi-like: the leading integer part ("2.0" -> 2, overflow clamps, "" / junk -> fallback).
inline int32_t parse_int(std::string_view s, int32_t fallback) { return data::parse_int_prefix(s).value_or(fallback); }

inline double parse_float(std::string_view s, double fallback) {
    double d = 0;
    return parse_number(s, d) ? d : fallback;
}

// Equal text (case ignored) or equal numbers.
inline bool same_value(std::string_view a, std::string_view b) {
    if (ascii_iequals(ascii_trim(a), ascii_trim(b))) return true;
    double x = 0, y = 0;
    return parse_number(a, x) && parse_number(b, y) && x == y;
}

inline std::string_view text_at(const std::vector<StoryParam>& v, size_t i) {
    return i < v.size() ? ascii_trim(v[i].text) : std::string_view();
}

inline bool is_sep(char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == ','; }

// Calls fn(entry) for each entry of a list parameter (the generic list parser: whitespace and commas [M]) until it returns
// true; false when it never does.
template <class Fn>
bool any_entry(std::string_view s, Fn fn) {
    while (!s.empty()) {
        while (!s.empty() && is_sep(s.front())) s.remove_prefix(1);
        size_t n = 0;
        while (n < s.size() && !is_sep(s[n])) ++n;
        if (n && fn(s.substr(0, n))) return true;
        s.remove_prefix(n);
    }
    return false;
}

// A list parameter, upper-cased.
inline std::vector<std::string> name_list(std::string_view s) {
    std::vector<std::string> out;
    any_entry(s, [&](std::string_view entry) {
        out.push_back(ascii_upper(entry));
        return false;
    });
    return out;
}

}  // namespace alamo::lua
