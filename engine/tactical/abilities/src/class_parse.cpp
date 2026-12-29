#include "class_parse.hpp"

#include <algorithm>

#include "alamo/data/values.hpp"
#include "alamo/data/xml_values.hpp"

namespace alamo::tactical::abilities {

float ClassParse::first_number(std::initializer_list<std::string_view> tags) const {
    for (std::string_view t : tags)
        if (const std::string_view v = e.text(t); !v.empty()) return data::xml_values::to_float(v);
    return 0.0f;
}

std::vector<std::string_view> ClassParse::names(std::string_view tag) const {
    std::vector<std::string_view> out;
    for (std::string_view text : e.texts(tag))
        for (std::string_view n : data::split_list(text)) out.push_back(n);
    return out;
}

std::vector<int32_t> ClassParse::object_types(std::string_view tag) const {
    std::vector<int32_t> out;
    for (std::string_view n : names(tag)) out.push_back(r.object_type ? r.object_type(n) : -1);
    return out;
}

int32_t ClassParse::object_type(std::string_view tag) const {
    const std::string_view n = e.text(tag);
    return n.empty() || !r.object_type ? -1 : r.object_type(n);
}

int32_t ClassParse::projectile(std::string_view tag) const {
    const std::string_view n = e.text(tag);
    return n.empty() || !r.projectile ? -1 : r.projectile(n);
}

bool ClassParse::all_allies() const { return flag("Apply_To_All_Allies") || flag("Affects_All_Allies"); }

float ClassParse::defense_bonus() const { return first_number({"Defense_Bonus_Percentage", "Enhancement_Percentage"}); }

void ClassParse::blob_color(AbilityLook& look) const {
    const std::vector<std::string_view> c = data::split_list(e.text("Blob_Color"));
    for (size_t k = 0; k < 4 && k < c.size(); ++k)
        look.blob_color[k] = std::clamp(data::parse_float_or(c[k], 255.0f) / 255.0f, 0.0f, 1.0f);
}

}  // namespace alamo::tactical::abilities
