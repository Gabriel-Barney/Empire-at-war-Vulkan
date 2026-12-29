#include "alamo/objects/ability_element.hpp"

#include <iterator>

#include "alamo/core/ascii.hpp"
#include "alamo/data/xml_values.hpp"

namespace alamo::objects {

namespace {
constexpr size_t kUsualFields = 24;  // most elements have fewer children

bool is_value(const AbilityElement::Field& f, AbilityValues values) {
    switch (values) {
        case AbilityValues::Retail: return !f.has_children && !f.text.empty();
        case AbilityValues::NotEmpty: return !f.text.empty();
        case AbilityValues::Every: break;
    }
    return true;
}

AbilityElement::Field field_at(const ObjectTypeDatabase& db, FieldIndex f) {
    const FieldColumns& fc = db.fields();
    return {db.tag_name(f), fc.text[f], fc.line[f], fc.child_count[f] > 0};
}
}  // namespace

ActivationStyle parse_activation_style(std::string_view text) {
    static constexpr std::string_view kNames[] = {"Global_Automatic", "Combat_Automatic", "Galactic_Automatic", "Space_Automatic",
                                                  "Ground_Automatic", "Ground_Activated", "Hero_Detected",      "Combat_Imminent",
                                                  "Special_Attack",   "Take_Damage",      "User_Input",         "Skirmish_Automatic"};
    const std::string_view t = ascii_trim(text);
    for (size_t i = 0; i < std::size(kNames); ++i)
        if (ascii_iequals(t, kNames[i])) return static_cast<ActivationStyle>(i + 1);
    return ActivationStyle::None;
}

AbilityElement::AbilityElement(const data::XmlNode& element, AbilityValues values)
    : tag_(element.name()), line_(element.line()), values_(values) {
    for (const data::XmlAttribute* a = element.attributes_begin(); a != element.attributes_end(); ++a)
        if (ascii_iequals(a->name, "Name")) names_.push_back(a->value);
    fields_.reserve(kUsualFields);
    for (data::XmlNode c = element.first_child(); c; c = c.next_sibling())
        fields_.push_back({c.name(), c.text_trimmed(), c.line(), static_cast<bool>(c.first_child())});
}

AbilityElement::AbilityElement(const ObjectTypeDatabase& db, FieldIndex element, AbilityValues values) : values_(values) {
    const FieldColumns& fc = db.fields();
    if (element >= fc.size()) return;
    tag_ = db.tag_name(element);
    line_ = fc.line[element];
    for (uint32_t i = 0; i < fc.attr_count[element]; ++i) {
        const XmlAttr& a = db.attributes()[fc.attr_begin[element] + i];
        if (ascii_iequals(a.name, "Name")) names_.push_back(a.value);
    }
    fields_.reserve(kUsualFields);
    for (FieldIndex f = element + 1; f < fc.size() && fc.depth[f] > fc.depth[element]; ++f)
        if (fc.parent[f] == element) fields_.push_back(field_at(db, f));
}

const AbilityElement::Field* AbilityElement::last(std::string_view tag) const {
    for (size_t i = fields_.size(); i-- > 0;)
        if (ascii_iequals(fields_[i].tag, tag) && is_value(fields_[i], values_)) return &fields_[i];
    return nullptr;
}

std::vector<AbilityElement::Field> AbilityElement::values() const {
    std::vector<Field> out;
    for (const Field& f : fields_)
        if (is_value(f, values_)) out.push_back(f);
    return out;
}

std::string_view AbilityElement::text(std::string_view tag) const {
    const Field* f = last(tag);
    return f ? f->text : std::string_view();
}

std::string_view AbilityElement::first_text(std::string_view tag) const {
    for (const Field& f : fields_)
        if (ascii_iequals(f.tag, tag)) return f.text;
    return {};
}

std::vector<std::string_view> AbilityElement::texts(std::string_view tag) const {
    std::vector<std::string_view> out;
    for (const Field& f : fields_)
        if (ascii_iequals(f.tag, tag) && is_value(f, values_)) out.push_back(f.text);
    return out;
}

std::vector<AbilityElement::Field> AbilityElement::all(std::string_view tag) const {
    std::vector<Field> out;
    for (const Field& f : fields_)
        if (ascii_iequals(f.tag, tag)) out.push_back(f);
    return out;
}

float AbilityElement::float_or(std::string_view tag, float fallback) const {
    const Field* f = last(tag);
    return f ? data::xml_values::to_float(f->text) : fallback;
}

int32_t AbilityElement::int_or(std::string_view tag, int32_t fallback) const {
    const Field* f = last(tag);
    return f ? data::xml_values::to_int(f->text) : fallback;
}

bool AbilityElement::bool_or(std::string_view tag, bool fallback) const {
    const Field* f = last(tag);
    return f ? data::xml_values::to_bool(f->text) : fallback;
}

std::string_view ability_text(const ObjectTypeDatabase& db, FieldIndex element, std::string_view tag, AbilityValues values) {
    const FieldColumns& fc = db.fields();
    std::string_view out;
    if (element >= fc.size()) return out;
    for (FieldIndex f = element + 1; f < fc.size() && fc.depth[f] > fc.depth[element]; ++f)
        if (fc.parent[f] == element && ascii_iequals(db.tag_name(f), tag) && is_value(field_at(db, f), values))
            out = fc.text[f];
    return out;
}

std::string_view ability_name(const ObjectTypeDatabase& db, FieldIndex element) {
    const FieldColumns& fc = db.fields();
    if (element >= fc.size()) return {};
    for (uint32_t i = 0; i < fc.attr_count[element]; ++i) {
        const XmlAttr& a = db.attributes()[fc.attr_begin[element] + i];
        if (ascii_iequals(a.name, "Name")) return ascii_trim(a.value);
    }
    return {};
}

}  // namespace alamo::objects
