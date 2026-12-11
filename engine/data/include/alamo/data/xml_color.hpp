#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>

#include "alamo/data/values.hpp"

namespace alamo::data {

enum class ColorChannels { Rgb, Rgba };

// Faction and route colors are byte values, sometimes fractional. Keep the caller's rounding policy.
// Opaque chart colors use the XML numeric reader and ignore any fourth token. Map values validate
// every supplied channel with the original strtof rules, including optional alpha.
inline std::optional<std::array<float, 4>> xml_color_bytes(std::string_view text, ColorChannels channels) {
    std::array<float, 4> v{0, 0, 0, 255};
    if (channels == ColorChannels::Rgb) {
        if (parse_floats(text, v.data(), 3) != 3) return std::nullopt;
    } else {
        size_t n = 0;
        size_t i = 0;
        while (i < text.size() && n < 4) {
            while (i < text.size() && (text[i] == ',' || std::isspace(static_cast<unsigned char>(text[i])))) ++i;
            if (i >= text.size()) break;
            size_t j = i;
            while (j < text.size() && text[j] != ',' && !std::isspace(static_cast<unsigned char>(text[j]))) ++j;
            const std::string tok(text.substr(i, j - i));
            char* end = nullptr;
            const float f = std::strtof(tok.c_str(), &end);
            if (end == tok.c_str() || !std::isfinite(f)) return std::nullopt;
            v[n++] = f;
            i = j;
        }
        if (n < 3) return std::nullopt;
    }
    for (float& channel : v) channel = std::clamp(channel, 0.0f, 255.0f);
    return v;
}

}  // namespace alamo::data
