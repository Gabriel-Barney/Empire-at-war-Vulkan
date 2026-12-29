// Reading a special ability's element: the value readers, and the fields that several classes spell the same way.
#pragma once
#include <initializer_list>
#include <string_view>
#include <vector>

#include "alamo/tactical/abilities/ability_data.hpp"

namespace alamo::tactical::abilities {

struct ClassParse {
    const objects::AbilityElement& e;
    const AbilityResolvers& r;

    float number(std::string_view tag, float fallback = 0.0f) const { return e.float_or(tag, fallback); }
    float first_number(std::initializer_list<std::string_view> tags) const;  // the first tag with a value, else 0
    bool flag(std::string_view tag) const { return e.bool_or(tag, false); }
    std::vector<std::string_view> names(std::string_view tag) const;  // a list: every occurrence appends (MCX1_RE_ANSWERS Q1)
    std::vector<int32_t> object_types(std::string_view tag) const;    // names() resolved, -1 for an unknown name
    int32_t object_type(std::string_view tag) const;                  // -1 without a value
    int32_t projectile(std::string_view tag) const;                   // -1 without a value

    bool all_allies() const;       // Apply_To_All_Allies / Affects_All_Allies
    float defense_bonus() const;   // Defense_Bonus_Percentage / Enhancement_Percentage
    void blob_color(AbilityLook& look) const;  // Blob_Color: R, G, B, A 0..255 [M]
};

}  // namespace alamo::tactical::abilities
