#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

struct AbImage {
    uint32_t width, height;
    std::vector<uint8_t> rgba;
};

AbImage ab_preview(const AbImage& image, uint32_t target_width);

int ab_diff(std::span<const std::string> args);
int ab_diff_batch(std::span<const std::string> args);
int ab_sheet(std::span<const std::string> args);
